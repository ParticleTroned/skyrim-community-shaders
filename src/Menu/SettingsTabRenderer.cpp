#include "SettingsTabRenderer.h"
#include "FeatureListRenderer.h"
#include "Menu/SettingsPage.h"
#include "Utils/UI.h"
#include "Utils/WinApi.h"

#include <format>
#include <imgui_internal.h>
#include <set>
#include <string>
#include <windows.h>

#include "BackgroundBlur.h"
#include "Features/ReverseZ.h"
#include "Features/ScreenshotFeature.h"
#include "Features/VR.h"
#include "Fonts.h"
#include "Globals.h"
#include "IconLoader.h"
#include "Layout.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "State.h"
#include "ThemeManager.h"
#include "Util.h"

using json = nlohmann::json;

namespace
{
	using FontRoleGuard = MenuFonts::FontRoleGuard;  // Convenience alias

	void DrawReadOnlyKeybinding(const char* label, const char* binding, const char* description)
	{
		const float startX = ImGui::GetCursorPosX();
		const float available = ImGui::GetContentRegionAvail().x;
		const float buttonWidth = ImGui::CalcTextSize(binding).x + ImGui::GetStyle().FramePadding.x * 2;
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(label);
		if (ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemSpacing.x + buttonWidth <= available)
			ImGui::SameLine(startX + available - buttonWidth);
		{
			const auto disabled = Util::DisableGuard(true);
			ImGui::Button(binding);
		}

		if (description && description[0] != '\0')
			Util::AddTooltip(description, ImGuiHoveredFlags_AllowWhenDisabled);
		ImGui::Spacing();
	}

	// Convert ImGui internal color names to user-friendly display names
	const char* GetFriendlyColorName(int colorIndex)
	{
		switch (colorIndex) {
		case ImGuiCol_Text:
			return "Text";
		case ImGuiCol_TextDisabled:
			return "Text (Disabled)";
		case ImGuiCol_WindowBg:
			return "Window Background";
		case ImGuiCol_ChildBg:
			return "Child Window Background";
		case ImGuiCol_PopupBg:
			return "Popup Background";
		case ImGuiCol_Border:
			return "Border";
		case ImGuiCol_BorderShadow:
			return "Border Shadow";
		case ImGuiCol_FrameBg:
			return "Frame Background";
		case ImGuiCol_FrameBgHovered:
			return "Frame Background (Hovered)";
		case ImGuiCol_FrameBgActive:
			return "Frame Background (Active)";
		case ImGuiCol_TitleBg:
			return "Title Bar Background";
		case ImGuiCol_TitleBgActive:
			return "Title Bar Background (Active)";
		case ImGuiCol_TitleBgCollapsed:
			return "Title Bar Background (Collapsed)";
		case ImGuiCol_MenuBarBg:
			return "Menu Bar Background";
		case ImGuiCol_ScrollbarBg:
			return "Scrollbar Background";
		case ImGuiCol_ScrollbarGrab:
			return "Scrollbar Grab";
		case ImGuiCol_ScrollbarGrabHovered:
			return "Scrollbar Grab (Hovered)";
		case ImGuiCol_ScrollbarGrabActive:
			return "Scrollbar Grab (Active)";
		case ImGuiCol_CheckMark:
			return "Checkbox Checkmark";
		case ImGuiCol_SliderGrab:
			return "Slider Grab";
		case ImGuiCol_SliderGrabActive:
			return "Slider Grab (Active)";
		case ImGuiCol_Button:
			return "Button";
		case ImGuiCol_ButtonHovered:
			return "Button (Hovered)";
		case ImGuiCol_ButtonActive:
			return "Button (Active)";
		case ImGuiCol_Header:
			return "Header";
		case ImGuiCol_HeaderHovered:
			return "Header (Hovered)";
		case ImGuiCol_HeaderActive:
			return "Header (Active)";
		case ImGuiCol_Separator:
			return "Separator";
		case ImGuiCol_SeparatorHovered:
			return "Separator (Hovered)";
		case ImGuiCol_SeparatorActive:
			return "Separator (Active)";
		case ImGuiCol_ResizeGrip:
			return "Resize Grip";
		case ImGuiCol_ResizeGripHovered:
			return "Resize Grip (Hovered)";
		case ImGuiCol_ResizeGripActive:
			return "Resize Grip (Active)";
		case ImGuiCol_InputTextCursor:
			return "Input Text Cursor";
		case ImGuiCol_Tab:
			return "Tab";
		case ImGuiCol_TabHovered:
			return "Tab (Hovered)";
		case ImGuiCol_TabSelected:
			return "Tab (Selected)";
		case ImGuiCol_TabSelectedOverline:
			return "Tab Selected Overline";
		case ImGuiCol_TabDimmed:
			return "Tab (Dimmed)";
		case ImGuiCol_TabDimmedSelected:
			return "Tab (Dimmed Selected)";
		case ImGuiCol_TabDimmedSelectedOverline:
			return "Tab Dimmed Selected Overline";
		case ImGuiCol_DockingPreview:
			return "Docking Preview";
		case ImGuiCol_DockingEmptyBg:
			return "Docking Empty Background";
		case ImGuiCol_PlotLines:
			return "Plot Lines";
		case ImGuiCol_PlotLinesHovered:
			return "Plot Lines (Hovered)";
		case ImGuiCol_PlotHistogram:
			return "Plot Histogram";
		case ImGuiCol_PlotHistogramHovered:
			return "Plot Histogram (Hovered)";
		case ImGuiCol_TableHeaderBg:
			return "Table Header Background";
		case ImGuiCol_TableBorderStrong:
			return "Table Border (Strong)";
		case ImGuiCol_TableBorderLight:
			return "Table Border (Light)";
		case ImGuiCol_TableRowBg:
			return "Table Row Background";
		case ImGuiCol_TableRowBgAlt:
			return "Table Row Background (Alternate)";
		case ImGuiCol_TextLink:
			return "Text Link";
		case ImGuiCol_TextSelectedBg:
			return "Text Selection Background";
		case ImGuiCol_TreeLines:
			return "Tree Lines";
		case ImGuiCol_DragDropTarget:
			return "Drag & Drop Target";
		case ImGuiCol_DragDropTargetBg:
			return "Drag & Drop Target Background";
		case ImGuiCol_UnsavedMarker:
			return "Unsaved Marker";
		case ImGuiCol_NavCursor:
			return "Navigation Cursor";
		case ImGuiCol_NavWindowingHighlight:
			return "Window Navigation Highlight";
		case ImGuiCol_NavWindowingDimBg:
			return "Window Navigation Dim Background";
		case ImGuiCol_ModalWindowDimBg:
			return "Modal Window Dim Background";
		default:
			return ImGui::GetStyleColorName(colorIndex);
		}
	}

	bool BeginTabItemWithFont(const char* label, Menu::FontRole role, ImGuiTabItemFlags flags = ImGuiTabItemFlags_None)
	{
		return MenuFonts::BeginTabItemWithFont(label, role, flags);
	}

	bool ComboWithFont(const char* label, int* currentItem, const char* const items[], int itemCount, Menu::FontRole role)
	{
		FontRoleGuard guard(role);
		return Util::Widgets::Combo(label, currentItem, items, itemCount);
	}

	bool IsPresetThemeSelected()
	{
		std::string selected = globals::menu->GetSettings().SelectedThemePreset;
		return !selected.empty() && ThemeManager::GetSingleton()->IsPresetTheme(selected);
	}

	void RenderSaveInfoText()
	{
		static int lastFrame = -2;
		const int frame = ImGui::GetFrameCount();
		const auto& context = *ImGui::GetCurrentContext();
		if (lastFrame != frame - 1 || context.ActiveIdHasBeenEditedThisFrame ||
			ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsMouseReleased(ImGuiMouseButton_Right) ||
			context.NavActivateId != 0)
			globals::menu->RequestThemeDirtyCheck();
		lastFrame = frame;
		if (!globals::menu->HasUnsavedTheme())
			return;
		MenuUI::PageNotice("Theme edits are not saved. Use Save Theme or Save As New Theme in Settings > Theme.", MenuUI::NoticeKind::Pending);
	}

	void ColorEditWithTooltip(const char* label, ImVec4& color, const char* tooltip, ImGuiColorEditFlags flags = 0)
	{
		Util::Widgets::ColorEdit4(label, (float*)&color, flags);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(tooltip);
		}
	}
}

void SettingsTabRenderer::RenderGeneralSettings(SettingsState& state, const std::function<void()>& drawStartup)
{
	MenuUI::SettingsPage page("Settings", {
											  { "startup", "Startup", "Choose which features load when the game starts.", "Features loaded at startup" },
											  { "vr_menu", "VR Menu", "Choose headset menu placement and size.", "Headset placement and presentation", globals::game::isVR },
											  { "vr_controls", "VR Controls", "Choose controller navigation and shortcuts.", "Controller bindings and pointer response", globals::game::isVR },
											  { "desktop", "Desktop Mirror", "Choose VR desktop presentation and focus.", "Desktop mirror and window behaviour", globals::game::isVR },
											  { "hotkeys", "Bindings", "Choose keyboard shortcuts.", "Keyboard shortcuts", true, true, nullptr },
											  { "behaviour", "Interface", "Choose menu behaviour, spacing, shape and opacity.", "Behaviour and layout", true, true, "Choose interaction and appearance" },
											  { "themes", "Theme", "Choose a theme, then refine its colours.", "Theme presets and palette", true, true, nullptr },
											  { "fonts", "Fonts", "Refine text size and font choices.", "Font families and sizes", true, true, "Refine readability" },
										  });
	if (page.Is("vr_menu"))
		VR::DrawMenuInterfaceSettings();
	if (page.Is("vr_controls"))
		VR::DrawControlInterfaceSettings();
	if (page.Is("desktop"))
		VR::DrawDesktopInterfaceSettings();
	if (page.Is("startup") && drawStartup)
		drawStartup();
	if (page.Is("hotkeys"))
		RenderKeybindingsTab(state);
	if (page.Is("behaviour")) {
		RenderBehaviorTab();
		RenderStylingTab();
	}
	if (page.Is("themes")) {
		RenderThemesTab();
		RenderColorsTab();
	}
	if (page.Is("fonts"))
		RenderFontsTab();
	RenderSaveInfoText();
}

void SettingsTabRenderer::RenderShaderSettings()
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Shader compilation");
	RenderShadersTab();
}

void SettingsTabRenderer::RenderShaderCacheActions()
{
	auto& menuSettings = globals::menu->GetSettings();
	bool skipConfirmation = menuSettings.SkipClearCacheConfirmation;
	if (Util::Widgets::Checkbox("Skip Clear Cache Confirmation", &skipConfirmation)) {
		globals::menu->SetUIPreferences(json{ { "Menu", { { "SkipClearCacheConfirmation", skipConfirmation } } } });
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Clear the shader cache immediately without confirmation.");
	}

	bool smartClearDefault = menuSettings.SmartClearShaderCacheDefault;
	if (Util::Widgets::Checkbox("Smart Clear by Default", &smartClearDefault)) {
		menuSettings.SmartClearShaderCacheDefault = smartClearDefault;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextWrapped(
			"Checked: click clears current-scene shaders; Shift-click clears all. Unchecked reverses these actions. Useful for controller-only VR.");
	}
}

void SettingsTabRenderer::RenderShaderShortcuts()
{
	auto& menu = *globals::menu;
	Util::InputComboWidget("Skip Compilation Key:", menu.GetSettings().SkipCompilationKey, menu.settingSkipCompilationKey, "Change##skip");
}

void SettingsTabRenderer::RenderShadersTab()
{
	auto shaderCache = globals::shaderCache;

	{
		ImGui::BeginDisabled(globals::features::reverseZ.IsActive());
		const SKSE::stl::scope_exit restoreDisabled([]() noexcept { ImGui::EndDisabled(); });
		bool useCustomShaders = shaderCache->IsEnableRequested();
		if (Util::Widgets::Checkbox("Use Custom Shaders", &useCustomShaders))
			shaderCache->SetEnabled(useCustomShaders);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(globals::features::reverseZ.IsActive() ?
									   "Reverse Z requires custom shaders. Disable Reverse Z and restart first." :
									   "Disabling this effectively disables all features. In VR, native render targets are restored first.");
	}

	bool useDiskCache = shaderCache->IsDiskCache();
	if (Util::Widgets::Checkbox("Enable Disk Cache", &useDiskCache)) {
		shaderCache->SetDiskCache(useDiskCache);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("On: saves prepared shaders to disk and allows their reuse on later launches. Off: prepares them again each launch, increasing startup work.");
	}

	bool skipUnchanged = shaderCache->IsSkipUnchangedShaders();
	ImGui::BeginDisabled(!useDiskCache);
	if (Util::Widgets::Checkbox("Skip Unchanged Shaders", &skipUnchanged)) {
		shaderCache->SetSkipUnchangedShaders(skipUnchanged);
	}
	ImGui::EndDisabled();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Reuses saved shaders when they still match your setup, reducing preparation time. Off rebuilds them even if unchanged. Requires Enable Disk Cache.");
	}

	bool useAsync = shaderCache->IsAsync();
	if (Util::Widgets::Checkbox("Enable Async", &useAsync)) {
		shaderCache->SetAsync(useAsync);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Prepares missing shaders in the background so gameplay can continue. Includes terrain tessellation and prewarming recorded terrain shaders when available. Some effects may appear late. Off waits for preparation, which can cause pauses, and stops terrain prewarming.");
	}

	if (shaderCache->GetTotalTasks() > 0) {
		ImGui::Text("Last shader cache build duration: %s",
			shaderCache->GetShaderStatsString(true, true).c_str());

		// Stacked bar showing compilation breakdown
		{
			uint64_t total = shaderCache->GetTotalTasks();
			uint64_t completed = shaderCache->GetCompletedTasks();
			uint64_t failed = shaderCache->GetFailedTasks();
			uint64_t cacheHits = shaderCache->GetCachedHitTasks();
			uint64_t diskHits = shaderCache->GetDiskHitTasks();
			uint64_t slow = shaderCache->GetSlowTasks();
			uint64_t verySlow = shaderCache->GetVerySlowTasks();
			// Compiled = tasks that actually went through compilation (excluding disk hits).
			// Cache hits are separate (returned early without queueing).
			uint64_t compiled = completed > diskHits ? completed - diskHits : 0;
			uint64_t fast = compiled > slow ? compiled - slow : 0;
			uint64_t medium = slow > verySlow ? slow - verySlow : 0;  // 2-8s

			struct Segment
			{
				uint64_t count;
				ImU32 color;
				const char* label;
			};
			Segment segments[] = {
				{ cacheHits, IM_COL32(120, 120, 120, 255), "Deduplicated" },
				{ diskHits, IM_COL32(70, 130, 200, 255), "Disk cache" },
				{ fast, IM_COL32(80, 180, 80, 255), "Fast (<2s)" },
				{ medium, IM_COL32(220, 180, 50, 255), "Slow (2-8s)" },
				{ verySlow, IM_COL32(220, 60, 60, 255), "Very slow (>=8s)" },
				{ failed, IM_COL32(160, 30, 30, 255), "Failed" },
			};

			float barHeight = 14.0f * Util::GetUIScale();
			float barWidth = ImGui::GetContentRegionAvail().x;
			ImVec2 cursor = ImGui::GetCursorScreenPos();
			ImDrawList* drawList = ImGui::GetWindowDrawList();

			// Background
			drawList->AddRectFilled(cursor, ImVec2(cursor.x + barWidth, cursor.y + barHeight), IM_COL32(40, 40, 40, 255));

			// Draw segments
			float x = cursor.x;
			for (auto& seg : segments) {
				if (seg.count == 0 || total == 0)
					continue;
				float segWidth = (static_cast<float>(seg.count) / static_cast<float>(total)) * barWidth;
				if (segWidth < 1.0f)
					segWidth = 1.0f;
				drawList->AddRectFilled(ImVec2(x, cursor.y), ImVec2(x + segWidth, cursor.y + barHeight), seg.color);
				x += segWidth;
			}

			// Reserve space and handle tooltip
			ImGui::Dummy(ImVec2(barWidth, barHeight));
			if (ImGui::IsItemHovered()) {
				ImGui::BeginTooltip();
				for (auto& seg : segments) {
					if (seg.count == 0)
						continue;
					float pct = total > 0 ? 100.0f * static_cast<float>(seg.count) / static_cast<float>(total) : 0.0f;
					ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(seg.color), "%s: %llu (%.1f%%)", seg.label, seg.count, pct);
				}
				ImGui::EndTooltip();
			}
		}

		auto state = globals::state;
		if (state->IsDeveloperMode()) {
			const auto threadLimits = shaderCache->GetCompilationThreadLimits();
			ImGui::Text("Threads: %d compile, %d background, %d pool | P-cores: %d",
				threadLimits.first,
				threadLimits.second,
				(int)shaderCache->compilationPool.get_thread_count(),
				(int)Util::GetPerformanceCoreCount());
		}
	}
	if (!globals::game::isVR)
		globals::features::reverseZ.DrawSettings();
}

void SettingsTabRenderer::RenderKeybindingsTab(
	SettingsState& state)
{
	auto& settings = globals::menu->GetSettings();

	Util::InputComboWidget(
		"Menu Toggle Key:",
		settings.ToggleKey,
		state.settingToggleKey,
		"Change##toggle");

	Util::InputComboWidget(
		"Custom Shaders Toggle Key:",
		settings.EffectToggleKey,
		state.settingsEffectsToggle,
		"Change##EffectToggle");

	Util::InputComboWidget(
		"Neural Rendering Toggle Key:", settings.NeuralRenderingToggleKey,
		state.settingNeuralRenderingToggleKey, "Change##NeuralRenderingToggle");
	if (auto tooltip = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted(globals::game::isVR ?
								   "Toggle NR without losing settings. Off removes NR rendering cost. Requires the NR DLL; unbound by default. Controller bindings: Settings > VR Controls > Controller shortcuts." :
								   "Toggle NR without losing settings. Off removes NR rendering cost. Requires the NR DLL; unbound by default.");

	Util::InputComboWidget(
		"Overlay Toggle Key:",
		settings.OverlayToggleKey,
		state.settingOverlayToggleKey,
		"Change##OverlayToggle");
	Util::AddTooltip("Shows or hides overlay windows enabled by individual features. Default key: F10.");

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Fixed shortcuts");
	DrawReadOnlyKeybinding("Reset Menu:", "Ctrl+Shift+End",
		"Reopen and restore menu geometry, sidebar, zoom and font sizing, including headset placement. Works while the menu is closed or locked.");
	DrawRenderDocShortcut();
}

void SettingsTabRenderer::RenderBehaviorTab()
{
	auto& themeSettings = globals::menu->GetSettings().Theme;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Menu behaviour");

	Util::Widgets::Checkbox("Hide Overview tabs", &globals::menu->GetSettings().HideOverviewTabs);
	Util::AddTooltip("Open settings directly without the Overview page. Remembers your selected tab during this session. Features without options show their explanation directly.");

	Util::Widgets::Checkbox("Show Icon Buttons in Header", &themeSettings.ShowActionIcons);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"On: header icons for Save, Load and Clear Cache. Off: text buttons below the header.");
	}

	if (themeSettings.ShowActionIcons) {
		ImGui::Indent();
		if (Util::Widgets::Checkbox("Use Monochrome Icons", &themeSettings.UseMonochromeIcons)) {
			globals::menu->pendingIconReload = true;
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Uses white monochrome icons that adapt to your theme's text color");
		}
		ImGui::SameLine();
		if (Util::Widgets::Checkbox("Use Monochrome CSX Logo", &themeSettings.UseMonochromeLogo)) {
			globals::menu->pendingIconReload = true;
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("On: the CSX logo follows the menu text color. Off: keeps the original colored logo.");
		}
		ImGui::Unindent();
	}

	Util::Widgets::Checkbox("Show Footer", &themeSettings.ShowFooter);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Show game version, swap chain and GPU information in the window footer.");
	}

	if (Util::Widgets::Checkbox("Auto-hide Feature List", &globals::menu->GetSettings().AutoHideFeatureList))
		FeatureListRenderer::ResetSidebarVisibility();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Hide the feature list automatically. Move the cursor to the left edge to reveal it.");
	}

	if (Util::Widgets::Checkbox("Require Shift to Dock", &globals::menu->GetSettings().RequireShiftToDock)) {
		ImGui::GetIO().ConfigDockingWithShift = globals::menu->GetSettings().RequireShiftToDock;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Require Shift-drag to dock/snap windows, preventing accidental docking.");
	}

	Util::Widgets::SliderFloat("Tooltip Hover Delay", &themeSettings.TooltipHoverDelay, 0.0f, 2.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Hover delay in seconds before a tooltip appears.");
	}

	if (!globals::game::isVR) {
		MenuUI::SectionPanelScope nestedSectionPanels;
		MenuUI::SectionHeading("Visual Effects");
		if (Util::Widgets::Checkbox("Background Blur", &themeSettings.BackgroundBlurEnabled))
			BackgroundBlur::SetEnabled(themeSettings.BackgroundBlurEnabled);
		Util::AddTooltip("Applies a blur effect to the background behind the menu window.");
	}
}

void SettingsTabRenderer::RenderThemesTab()
{
	static MenuUI::ActionFeedback feedback;
	const auto showFeedback = SKSE::stl::scope_exit([&] { feedback.Draw(); });
	auto& themeSettings = globals::menu->GetSettings().Theme;

	// Static variables for popup state and new theme creation
	static Util::ConfirmationPopup deleteThemePopup("Delete Theme", "", "Delete", "Cancel");
	static Util::ConfirmationPopup switchThemePopup;
	static std::string pendingTheme;
	static std::string pendingSourceTheme;
	static int lastThemeFrame = -2;
	const int frame = ImGui::GetFrameCount();
	if (lastThemeFrame != frame - 1) {
		switchThemePopup = {};
		pendingTheme.clear();
		pendingSourceTheme.clear();
	}
	lastThemeFrame = frame;
	static std::string pendingDeleteTheme;
	static bool showCreateThemePopup = false;
	static MenuUI::ActionFeedback createFeedback;
	static char newThemeName[128] = "";
	static char newThemeDisplayName[128] = "";
	static char newThemeDescription[256] = "";
	static bool showValidationError = false;

	// Update feedback tracking
	static bool showUpdateFeedback = false;
	struct ChangedSetting
	{
		std::string path;
		std::string oldValue;
		std::string newValue;
	};
	static std::vector<ChangedSetting> changedSettings;
	static bool updateSuccess = false;

	// Theme Preset Selection
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Theme Preset");

	// Get theme manager
	auto themeManager = ThemeManager::GetSingleton();

	// Get available themes (force discovery if not done)
	if (!themeManager->IsDiscovered()) {
		themeManager->DiscoverThemes();
	}

	const auto& themes = themeManager->GetThemes();

	// Create dropdown items - using static storage to avoid dangling pointers
	static std::vector<std::string> displayNames;
	static std::vector<const char*> items;

	// Clear and rebuild the lists
	displayNames.clear();
	items.clear();

	// Reserve capacity to prevent reallocations that would invalidate pointers
	displayNames.reserve(themes.size());
	items.reserve(themes.size());

	for (const auto& theme : themes) {
		displayNames.push_back(theme.displayName);
		items.push_back(displayNames.back().c_str());
	}

	// Keep an unnamed or missing theme unselected until a preset is applied.
	int currentItem = -1;
	std::string currentThemePreset = globals::menu->GetSettings().SelectedThemePreset;

	for (size_t i = 0; i < themes.size(); ++i) {
		if (themes[i].name == currentThemePreset) {
			currentItem = static_cast<int>(i);
			break;
		}
	}

	const auto applyTheme = [&](const std::string& selectedTheme) {
		if (!globals::menu->LoadThemePreset(selectedTheme)) {
			feedback = { "Could not apply the selected theme. Your current appearance is retained.", true };
			return false;
		}
		currentThemePreset = selectedTheme;
		currentItem = -1;
		for (size_t i = 0; i < themes.size(); ++i) {
			if (themes[i].name == currentThemePreset) {
				currentItem = static_cast<int>(i);
				break;
			}
		}
		showUpdateFeedback = false;
		feedback = {};
		return true;
	};
	const auto requestThemeSwitch = [&](const std::string& selectedTheme) {
		// A cached display result must never authorize discarding theme edits.
		globals::menu->RequestThemeDirtyCheck();
		if (globals::menu->HasUnsavedTheme()) {
			pendingTheme = selectedTheme;
			pendingSourceTheme = currentThemePreset;
			switchThemePopup = Util::ConfirmationPopup("Discard Theme Changes",
				"Switching themes discards your unsaved theme changes.", "Discard & Switch", "Cancel");
			switchThemePopup.Request();
			return false;
		}
		return applyTheme(selectedTheme);
	};

	// Theme preset dropdown
	const int previousItem = currentItem;
	if (ComboWithFont("##ThemePreset", &currentItem, items.data(), static_cast<int>(items.size()), Menu::FontRole::Body)) {
		const std::string selectedTheme = themes[currentItem].name;
		currentItem = previousItem;
		if (selectedTheme != currentThemePreset)
			requestThemeSwitch(selectedTheme);
	}

	if (ImGui::Button("Refresh")) {
		themeManager->RefreshThemes();
		// Ensure a valid theme is still selected
		const auto* themeInfo = themeManager->GetThemeInfo(currentThemePreset);
		if (!themeInfo && !currentThemePreset.empty()) {
			const bool switched = requestThemeSwitch("Default");
			if (switchThemePopup.IsOpen())
				feedback = { "The selected theme is missing. Your current edits are retained until you confirm switching to Default." };
			else if (switched)
				feedback = { "The selected theme is missing. Default has been applied." };
		}

		currentItem = -1;
		for (size_t i = 0; i < themes.size(); ++i) {
			if (themes[i].name == currentThemePreset) {
				currentItem = static_cast<int>(i);
				break;
			}
		}
	}

	ImGui::SameLine();
	if (ImGui::Button("Open Themes Folder")) {
		std::filesystem::path themesPath = Util::PathHelpers::GetThemesRealPath();
		feedback.error = !Util::OpenInShell(themesPath, feedback.message);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Opens the Themes folder where you can add custom theme files.");
	}

	// Selected theme section: name + description
	ImGui::Spacing();
	ImGui::Separator();
	if (currentItem >= 0 && currentItem < static_cast<int>(themes.size())) {
		ImGui::Spacing();
		const auto& selectedTheme = themes[currentItem];
		ImGui::Text("Selected Theme: ");
		ImGui::SameLine(0, 0);
		ImGui::TextColored(themeSettings.StatusPalette.InfoColor, "%s", selectedTheme.displayName.c_str());
		if (auto tooltip = Util::HoverTooltipWrapper()) {
			if (!selectedTheme.description.empty())
				ImGui::TextWrapped("%s", selectedTheme.description.c_str());
			ImGui::TextUnformatted("Save CSX settings to keep your theme selection.");
		}
	}
	ImGui::Spacing();

	const bool isPreset = IsPresetThemeSelected();
	auto* currentThemeInfo = themeManager->GetThemeInfo(currentThemePreset);

	if (!isPreset) {
		if (Util::ButtonWithFlash("Save Theme")) {
			if (currentThemeInfo) {
				// Get current settings
				json currentThemeJson;
				globals::menu->SaveTheme(currentThemeJson);

				// Get saved theme settings for comparison
				json savedThemeJson = currentThemeInfo->themeData["Theme"];

				// Compare and collect changed settings (with old/new values)
				changedSettings.clear();
				std::function<void(const std::string&, const json&, const json&)> diffWalker;
				diffWalker = [&](const std::string& path, const json& oldVal, const json& newVal) {
					// Handle objects by recursing through union of keys
					if (oldVal.is_object() && newVal.is_object()) {
						std::set<std::string> keys;
						for (auto& [k, _] : oldVal.items()) keys.insert(k);
						for (auto& [k, _] : newVal.items()) keys.insert(k);
						for (const auto& k : keys) {
							auto nextPath = path.empty() ? k : path + "." + k;
							const json& oldChild = oldVal.contains(k) ? oldVal[k] : json();
							const json& newChild = newVal.contains(k) ? newVal[k] : json();
							diffWalker(nextPath, oldChild, newChild);
						}
						return;
					}

					// For arrays or primitives, record if different
					if (oldVal != newVal) {
						changedSettings.push_back({ path.empty() ? "<root>" : path,
							oldVal.is_null() ? "null" : oldVal.dump(),
							newVal.is_null() ? "null" : newVal.dump() });
					}
				};

				diffWalker("", savedThemeJson, currentThemeJson["Theme"]);

				logger::info("Attempting to update theme: '{}'", currentThemePreset);

				// Overwrite the current theme with updated settings
				std::string saveError;
				if (themeManager->SaveTheme(currentThemePreset, currentThemeJson["Theme"],
						currentThemeInfo->displayName, currentThemeInfo->description, saveError)) {
					globals::menu->AcceptCurrentThemeAsSaved();
					feedback = {};
					logger::info("Theme '{}' updated successfully", currentThemePreset);
					updateSuccess = true;
					showUpdateFeedback = true;
				} else {
					logger::error("Failed to update theme: '{}'", currentThemePreset);
					feedback = { saveError, true };
					updateSuccess = false;
					showUpdateFeedback = true;
					changedSettings.clear();
				}
			} else {
				logger::warn("Cannot update theme '{}' - theme info not found", currentThemePreset);
				updateSuccess = false;
				showUpdateFeedback = true;
				changedSettings.clear();
			}
		}
		currentThemeInfo = themeManager->GetThemeInfo(currentThemePreset);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Updates the currently selected theme (%s) with your current settings", currentThemePreset.c_str());
		}

		ImGui::SameLine();
	}

	if (Util::ButtonWithFlash("Save As New Theme")) {
		showCreateThemePopup = true;
		createFeedback = {};
		memset(newThemeName, 0, sizeof(newThemeName));
		memset(newThemeDisplayName, 0, sizeof(newThemeDisplayName));
		memset(newThemeDescription, 0, sizeof(newThemeDescription));
		showValidationError = false;
	}

	if (!isPreset && currentThemeInfo && !currentThemeInfo->filePath.empty()) {
		ImGui::SameLine();
		if (Util::ErrorButtonWithFlash("Delete")) {
			pendingDeleteTheme = currentThemePreset;
			deleteThemePopup.message =
				"Are you sure you want to delete the theme '" +
				(currentThemeInfo->displayName.empty() ? currentThemePreset : currentThemeInfo->displayName) +
				"'?\n\nThis will permanently remove the theme file. This cannot be undone.";
			deleteThemePopup.Request();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Delete the theme file for '%s'. This cannot be undone.",
				(currentThemeInfo->displayName.empty() ? currentThemePreset : currentThemeInfo->displayName).c_str());
		}
	}

	if (showUpdateFeedback) {
		if (updateSuccess) {
			std::string details;
			for (const auto& change : changedSettings)
				details += std::format("{}: {} -> {}\n", change.path, change.oldValue, change.newValue);
			MenuUI::PageNotice(changedSettings.empty() ? "Theme saved. No changes detected." : "Theme saved.", MenuUI::NoticeKind::Information, details);
		} else {
			MenuUI::PageNotice("Failed to update theme.", MenuUI::NoticeKind::Error);
		}
	}

	// Create Theme Popup
	if (showCreateThemePopup) {
		ImGui::OpenPopup("Create New Theme");
	}

	// Popup modal for creating new theme
	if (auto popup = Util::CenteredPopupModal("Create New Theme", &showCreateThemePopup)) {
		ImGui::Text("Create a new theme with your current settings:");
		ImGui::Separator();

		std::string safeNewThemeName;
		bool isThemeNameEmpty = false;
		bool isDuplicateName = false;
		bool isDuplicateDisplayName = false;
		const auto validateName = [&] {
			safeNewThemeName = Util::FileHelpers::SanitizeFileName(newThemeName);
			isThemeNameEmpty = safeNewThemeName.empty();
			isDuplicateName = isDuplicateDisplayName = false;
			for (const auto& theme : themes) {
				isDuplicateName |= Util::IEquals(theme.name, safeNewThemeName);
				isDuplicateDisplayName |= newThemeDisplayName[0] != 0 && Util::IEquals(theme.displayName, newThemeDisplayName);
			}
		};
		validateName();
		bool isThemeNameError = isThemeNameEmpty || isDuplicateName;

		// Highlight the input field if invalid and validation error is shown
		if (isThemeNameError && showValidationError) {
			ImGui::PushStyleColor(ImGuiCol_Border, Util::Colors::GetError());
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
		}

		Util::Widgets::InputText("Theme Name", newThemeName, sizeof(newThemeName));

		if (isThemeNameError && showValidationError) {
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
		}

		// Show inline error message
		if (showValidationError) {
			if (isThemeNameEmpty) {
				ImGui::TextColored(Util::Colors::GetError(), "Theme name is required");
			} else if (isDuplicateName) {
				ImGui::TextColored(Util::Colors::GetError(), "A theme with this name already exists");
			}
		}

		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("File name for the theme (without .json extension)");
		}

		// Highlight the input field if invalid and validation error is shown
		if (isDuplicateDisplayName && showValidationError) {
			ImGui::PushStyleColor(ImGuiCol_Border, Util::Colors::GetError());
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
		}

		Util::Widgets::InputText("Display Name", newThemeDisplayName, sizeof(newThemeDisplayName));

		if (isDuplicateDisplayName && showValidationError) {
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
			ImGui::TextColored(Util::Colors::GetError(), "A theme with this display name already exists");
		}

		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Human-readable name shown in the dropdown");
		}

		Util::Widgets::InputTextMultiline("Description", newThemeDescription, sizeof(newThemeDescription),
			ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 4));
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Optional description for the theme");
		}

		ImGui::Separator();

		// Buttons
		if (Util::ButtonWithFlash("Create Theme")) {
			validateName();
			if (!isThemeNameEmpty && !isDuplicateName && !isDuplicateDisplayName) {
				// Valid theme name, reset error state and proceed
				showValidationError = false;

				// Use the existing SaveTheme method to serialize the theme settings
				json currentThemeJson;
				globals::menu->SaveTheme(currentThemeJson);

				std::string displayName = strlen(newThemeDisplayName) > 0 ? std::string(newThemeDisplayName) : std::string(newThemeName);
				std::string description = strlen(newThemeDescription) > 0 ? std::string(newThemeDescription) : "";

				logger::info("Attempting to save new theme: '{}' with display name: '{}'", safeNewThemeName, displayName);

				std::string saveError;
				if (themeManager->SaveTheme(safeNewThemeName, currentThemeJson["Theme"], displayName, description, saveError, false)) {
					logger::info("Theme saved successfully. Loading theme preset: '{}'", safeNewThemeName);
					// Theme created successfully, load it and exit create mode
					if (!globals::menu->LoadThemePreset(safeNewThemeName))
						feedback = { "Theme file saved, but it could not be applied. Your current appearance is retained.", true };
					showValidationError = false;
					showCreateThemePopup = false;
					ImGui::CloseCurrentPopup();
					logger::info("Theme creation complete. Total themes: {}", themeManager->GetThemes().size());
				} else {
					logger::error("Failed to save theme: '{}'", newThemeName);
					createFeedback = { saveError, true };
				}
			} else {
				// Empty theme name, show validation error
				showValidationError = true;
			}
		}

		ImGui::SameLine();
		if (ImGui::Button("Cancel")) {
			showCreateThemePopup = false;
			ImGui::CloseCurrentPopup();
		}
		createFeedback.Draw();
	}

	if (deleteThemePopup.Draw()) {
		const auto* target = themeManager->GetThemeInfo(pendingDeleteTheme);
		if (!target || target->filePath.empty()) {
			feedback = { "The theme to delete is no longer available. Refresh the theme list.", true };
		} else {
			auto result = Util::FileHelpers::SafeDelete(target->filePath, "Theme '" + pendingDeleteTheme + "'");
			if (result.success) {
				themeManager->RefreshThemes();
				if (globals::menu->GetSettings().SelectedThemePreset == pendingDeleteTheme)
					requestThemeSwitch("Default");
			} else {
				feedback = { result.errorMessage, true };
			}
		}
		pendingDeleteTheme.clear();
	}
	if (switchThemePopup.Draw()) {
		if (globals::menu->GetSettings().SelectedThemePreset == pendingSourceTheme)
			applyTheme(pendingTheme);
		else
			feedback = { "The current theme changed while confirmation was open. Select the theme again.", true };
	}
	if (!switchThemePopup.IsOpen()) {
		pendingTheme.clear();
		pendingSourceTheme.clear();
	}
}

void SettingsTabRenderer::RenderFontsTab()
{
	auto* menuInstance = globals::menu;
	auto& themeSettings = menuInstance->GetSettings().Theme;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Font");

	bool& useAutoFont = menuInstance->GetSettings().UseResolutionFont;
	if (Util::Widgets::Checkbox("Use resolution-based font size", &useAutoFont)) {
		if (!useAutoFont) {
			// Seed the fixed-size slider with the current effective size so it doesn't jump
			float effective = ThemeManager::ResolveFontSize(*menuInstance);
			themeSettings.FontSize = std::clamp(effective, ThemeManager::Constants::MIN_FONT_SIZE, ThemeManager::Constants::MAX_FONT_SIZE);
		}
		menuInstance->pendingFontReload = true;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Scale UI fonts with screen resolution. Disable for a fixed size.");
	}

	ImGui::BeginDisabled(useAutoFont);
	if (Util::Widgets::SliderFloat("Base Font Size", &themeSettings.FontSize, ThemeManager::Constants::MIN_FONT_SIZE, ThemeManager::Constants::MAX_FONT_SIZE, "%.0f")) {
		menuInstance->pendingFontReload = true;
	}
	ImGui::EndDisabled();

	float effectiveNow = ThemeManager::ResolveFontSize(*menuInstance);
	ImGui::Text("Effective size: %.0f px", std::round(effectiveNow));

	static Util::Fonts::Catalog fontCatalog;
	static bool catalogInitialized = false;
	auto refreshFontCatalog = [&]() {
		fontCatalog = Util::Fonts::DiscoverFontCatalog();
	};

	if (!catalogInitialized) {
		refreshFontCatalog();
		catalogInitialized = true;
	}

	ImGui::Spacing();
	MenuUI::SectionHeading("Font Roles");

	if (fontCatalog.families.empty()) {
		Util::Text::Warning("No fonts found. Place .ttf files in Interface/CommunityShaders/Fonts/");
	}

	for (size_t roleIndex = 0; roleIndex < Menu::FontRoleDescriptors.size(); ++roleIndex) {
		auto role = static_cast<Menu::FontRole>(roleIndex);
		auto descriptor = Menu::FontRoleDescriptors[roleIndex];
		auto& roleSettings = themeSettings.FontRoles[roleIndex];

		ImGui::PushID(static_cast<int>(roleIndex));
		MenuUI::SectionPanelScope nestedSectionPanels;
		MenuUI::SectionHeading(descriptor.displayName.data());

		int familyIndex = 0;
		if (!fontCatalog.families.empty()) {
			for (size_t i = 0; i < fontCatalog.families.size(); ++i) {
				if (Util::IEquals(fontCatalog.families[i].name, roleSettings.Family)) {
					familyIndex = static_cast<int>(i);
					break;
				}
			}
			if (familyIndex >= static_cast<int>(fontCatalog.families.size())) {
				familyIndex = 0;
			}
		}

		const char* familyPreview = fontCatalog.families.empty() ? "No families" : fontCatalog.families[familyIndex].displayName.c_str();
		std::string familyLabel = std::format("{} Family##{}", descriptor.displayName, roleIndex);
		{
			FontRoleGuard familyComboFont(Menu::FontRole::Body);
			if (auto combo = Util::Widgets::ComboBox(familyLabel.c_str(), familyPreview)) {
				if (fontCatalog.families.empty()) {
					Util::Text::Disabled("No font families available");
				} else {
					for (int i = 0; i < static_cast<int>(fontCatalog.families.size()); ++i) {
						bool isSelected = (i == familyIndex);
						if (ImGui::Selectable(fontCatalog.families[i].displayName.c_str(), isSelected)) {
							familyIndex = i;
							if (!isSelected) {
								const auto& newFamily = fontCatalog.families[i];
								roleSettings.Family = newFamily.name;
								if (!newFamily.styles.empty()) {
									const auto& firstStyle = newFamily.styles.front();
									roleSettings.Style = firstStyle.style;
									roleSettings.File = firstStyle.file;
								} else {
									roleSettings.Style.clear();
									roleSettings.File.clear();
								}
								if (role == Menu::FontRole::Body) {
									themeSettings.FontName = roleSettings.File;
								}
								menuInstance->pendingFontReload = true;
							}
						}
						if (isSelected) {
							ImGui::SetItemDefaultFocus();
						}
					}
				}
			}
		}

		const Util::Fonts::FamilyInfo* selectedFamily = (fontCatalog.families.empty()) ? nullptr : &fontCatalog.families[familyIndex];
		if (selectedFamily && selectedFamily->styles.empty()) {
			Util::Text::Warning("No style variants found for this family.");
		} else if (selectedFamily) {
			int styleIndex = 0;
			for (size_t s = 0; s < selectedFamily->styles.size(); ++s) {
				if (Util::IEquals(selectedFamily->styles[s].style, roleSettings.Style)) {
					styleIndex = static_cast<int>(s);
					break;
				}
			}
			if (styleIndex >= static_cast<int>(selectedFamily->styles.size())) {
				styleIndex = 0;
			}
			const char* stylePreview = selectedFamily->styles.empty() ? "No styles" : selectedFamily->styles[styleIndex].displayName.c_str();
			std::string styleLabel = std::format("{} Style##{}", descriptor.displayName, roleIndex);
			{
				FontRoleGuard styleComboFont(Menu::FontRole::Body);
				if (auto combo = Util::Widgets::ComboBox(styleLabel.c_str(), stylePreview)) {
					for (int s = 0; s < static_cast<int>(selectedFamily->styles.size()); ++s) {
						bool isSelected = (s == styleIndex);
						if (ImGui::Selectable(selectedFamily->styles[s].displayName.c_str(), isSelected)) {
							if (!isSelected) {
								const auto& chosen = selectedFamily->styles[s];
								roleSettings.Style = chosen.style;
								roleSettings.File = chosen.file;
								roleSettings.Family = selectedFamily->name;
								if (role == Menu::FontRole::Body) {
									themeSettings.FontName = roleSettings.File;
								}
								menuInstance->pendingFontReload = true;
							}
						}
						if (isSelected) {
							ImGui::SetItemDefaultFocus();
						}
					}
				}
			}
		}

		ImGui::TextDisabled("File: %s", roleSettings.File.c_str());

		std::string scaleLabel = std::format("{} Scale##{}", descriptor.displayName, roleIndex);
		if (Util::Widgets::SliderFloat(scaleLabel.c_str(), &roleSettings.SizeScale, 0.5f, 2.5f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
			menuInstance->pendingFontReload = true;
		}
		ImGui::SameLine();
		std::string resetLabel = std::format("Reset##Scale{}", roleIndex);
		if (ImGui::Button(resetLabel.c_str())) {
			roleSettings.SizeScale = Menu::GetFontRoleDefaultScale(role);
			menuInstance->pendingFontReload = true;
		}

		// Add Feature Title Scale slider under Title font role
		if (role == Menu::FontRole::Title) {
			Util::Widgets::SliderFloat("Feature Header Scale", &themeSettings.FeatureHeading.FeatureTitleScale, 1.0f, 3.0f, "%.1fx", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Scale multiplier for feature title text in the Settings tab.");
			}
			ImGui::SameLine();
			if (ImGui::Button("Reset##FeatureHeaderScale")) {
				themeSettings.FeatureHeading.FeatureTitleScale = ThemeManager::Constants::DEFAULT_FEATURE_TITLE_SCALE;
			}
		}

		ImGui::Separator();
		ImGui::PopID();
	}

	if (ImGui::Button("Refresh Font Families")) {
		refreshFontCatalog();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Rescan the Fonts directory after adding or removing font files.");
	}
}

void SettingsTabRenderer::RenderStylingTab()
{
	auto& settings = globals::menu->GetSettings();
	auto& themeSettings = settings.Theme;
	auto& style = themeSettings.Style;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Menu size");
	if (ImGui::Button("Reset Menu"))
		globals::menu->RequestLayoutReset();
	Util::AddTooltip("Restore menu geometry, sidebar, zoom and font sizing. Emergency shortcut: Ctrl+Shift+End.");
	if (Util::Widgets::SliderFloat("Global Scale", &settings.GlobalScale, -1.f, 1.f, "%.2f")) {
		ImGui::GetStyle().FontScaleMain = MenuUI::Layout::EffectiveScale(settings.GlobalScale,
			ImGui::GetIO().FontDefault->LegacySize, ImGui::GetIO().DisplaySize, ImGui::GetStyle().FontScaleDpi);
	}
	Util::AddTooltip("Save this zoom with Save settings. Changing the theme keeps your zoom.");
	ImGui::Text("Effective zoom: %.0f%%", ImGui::GetStyle().FontScaleMain * 100.0f);
	Util::AddTooltip("Zoom is limited to keep the menu usable on the current display. Zero on the slider means 100%.");

	MenuUI::SectionHeading("Menu transparency");
	const auto transparency = [&](const char* label, float& opacity, float inherited, const char* help) {
		float percent = (1.0f - MenuUI::SurfaceOpacity::Resolve(opacity, inherited)) * 100.0f;
		if (Util::Widgets::SliderFloat(label, &percent, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
			opacity = 1.0f - percent / 100.0f;
			globals::menu->RequestThemeDirtyCheck();
		}
		Util::AddTooltip(help);
	};
	transparency("Header transparency", themeSettings.SurfaceOpacity.Header, 0.0f,
		"Top header backing, or its button strip when docked. 0% is solid; 100% adds no backing. Text and icons stay clear.");
	transparency("Background transparency", themeSettings.SurfaceOpacity.Background, themeSettings.Palette.Background.w,
		"Main menu background. 0% is solid; 100% is transparent. Header and content backing remain separate layers.");
	transparency("Content transparency", themeSettings.SurfaceOpacity.Content, themeSettings.Palette.Background.w,
		"Darker navigation and settings area over the menu background. 0% is solid; 100% removes this layer. Controls stay visible.");
	if (ImGui::Button("Reset transparency")) {
		themeSettings.SurfaceOpacity = {};
		globals::menu->RequestThemeDirtyCheck();
	}
	Util::AddTooltip("Restore the current theme's background and content opacity, with no extra header backing. Save with Save Theme.");

	MenuUI::SectionHeading("Layout");

	Util::Widgets::SliderFloat2("Window Padding", (float*)&style.WindowPadding, 0.0f, 20.0f, "%.0f");
	Util::Widgets::SliderFloat2("Frame Padding", (float*)&style.FramePadding, 0.0f, 40.0f, "%.0f");
	Util::AddTooltip("Applied immediately. Detail controls keep enough vertical padding for readable text.");
	Util::Widgets::SliderFloat2("Item Spacing", (float*)&style.ItemSpacing, 0.0f, 20.0f, "%.0f");
	Util::Widgets::SliderFloat2("Item Inner Spacing", (float*)&style.ItemInnerSpacing, 0.0f, 20.0f, "%.0f");
	Util::Widgets::SliderFloat("Indent Spacing", &style.IndentSpacing, 0.0f, 30.0f, "%.0f");
	float scrollbarSize = std::max(style.ScrollbarSize, ThemeManager::Constants::MIN_SCROLLBAR_SIZE);
	if (Util::Widgets::SliderFloat("Scrollbar Size", &scrollbarSize, ThemeManager::Constants::MIN_SCROLLBAR_SIZE, ThemeManager::Constants::MAX_SCROLLBAR_SIZE, "%.0f"))
		style.ScrollbarSize = scrollbarSize;
	Util::AddTooltip("Applied immediately. The minimum keeps scrolling targets usable in VR.");
	Util::Widgets::SliderFloat("Grab Min Size", &style.GrabMinSize, 1.0f, 64.0f, "%.0f");
	Util::AddTooltip("Applied immediately. Detail sliders also enforce a text-sized minimum handle.");

	MenuUI::SectionHeading("Scrollbar Opacity");
	Util::Widgets::SliderFloat("Track Opacity", &themeSettings.ScrollbarOpacity.Background, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Scrollbar track opacity: background behind the draggable thumb.");
	Util::Widgets::SliderFloat("Thumb Opacity", &themeSettings.ScrollbarOpacity.Thumb, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Scrollbar thumb opacity: the draggable part.");
	Util::Widgets::SliderFloat("Thumb Hovered Opacity", &themeSettings.ScrollbarOpacity.ThumbHovered, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Controls the opacity of the scrollbar thumb when hovered.");
	Util::Widgets::SliderFloat("Thumb Active Opacity", &themeSettings.ScrollbarOpacity.ThumbActive, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Controls the opacity of the scrollbar thumb when being dragged.");

	MenuUI::SectionHeading("Borders");
	Util::Widgets::SliderFloat("Window Border Size", &style.WindowBorderSize, 0.0f, 5.0f, "%.0f");
	Util::Widgets::SliderFloat("Child Border Size", &style.ChildBorderSize, 0.0f, 5.0f, "%.0f");
	Util::Widgets::SliderFloat("Popup Border Size", &style.PopupBorderSize, 0.0f, 5.0f, "%.0f");
	Util::Widgets::SliderFloat("Frame Border Size", &style.FrameBorderSize, 0.0f, 5.0f, "%.0f");
	Util::Widgets::SliderFloat("Tab Border Size", &style.TabBorderSize, 0.0f, 5.0f, "%.0f");
	Util::Widgets::SliderFloat("Tab Bar Border Size", &style.TabBarBorderSize, 0.0f, 5.0f, "%.0f");

	MenuUI::SectionHeading("Rounding");
	Util::Widgets::SliderFloat("Window Rounding", &style.WindowRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Child Rounding", &style.ChildRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Frame Rounding", &style.FrameRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Popup Rounding", &style.PopupRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Scrollbar Rounding", &style.ScrollbarRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Grab Rounding", &style.GrabRounding, 0.0f, 12.0f, "%.0f");
	Util::Widgets::SliderFloat("Tab Rounding", &style.TabRounding, 0.0f, 12.0f, "%.0f");

	MenuUI::SectionHeading("Tables");
	Util::Widgets::SliderFloat2("Cell Padding", (float*)&style.CellPadding, 0.0f, 20.0f, "%.0f");
	Util::Widgets::SliderAngle("Table Angled Headers Angle", &style.TableAngledHeadersAngle, -50.0f, +50.0f);

	MenuUI::SectionHeading("Widgets");
	{
		FontRoleGuard comboFont(Menu::FontRole::Body);
		Util::Widgets::Combo("Color Button Position", (int*)&style.ColorButtonPosition, "Left\0Right\0");
	}
	Util::Widgets::SliderFloat2("Button Text Align", (float*)&style.ButtonTextAlign, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Alignment applies when a button is larger than its text content.");
	Util::Widgets::SliderFloat2("Selectable Text Align", (float*)&style.SelectableTextAlign, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Alignment applies when a selectable is larger than its text content.");
	Util::Widgets::SliderFloat("Separator Text Border Size", &style.SeparatorTextBorderSize, 0.0f, 10.0f, "%.0f");
	Util::Widgets::SliderFloat2("Separator Text Align", (float*)&style.SeparatorTextAlign, 0.0f, 1.0f, "%.2f");
	Util::Widgets::SliderFloat2("Separator Text Padding", (float*)&style.SeparatorTextPadding, 0.0f, 40.0f, "%.0f");
	Util::Widgets::SliderFloat("Log Slider Deadzone", &style.LogSliderDeadzone, 0.0f, 12.0f, "%.0f");

	MenuUI::SectionHeading("Docking");
	Util::Widgets::SliderFloat("Docking Splitter Size", &style.DockingSeparatorSize, 0.0f, 12.0f, "%.0f");
}

void SettingsTabRenderer::RenderColorsTab()
{
	auto& themeSettings = globals::menu->GetSettings().Theme;
	auto& colors = themeSettings.FullPalette;
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Colours");

	// Color filter at the top with search icon
	static ImGuiTextFilter colorFilter;

	const float scale = Util::GetSearchUIScale();
	const float iconSize = ThemeManager::Constants::SEARCH_ICON_SIZE * scale;
	const float iconSpace = iconSize + ThemeManager::Constants::SEARCH_INPUT_PADDING_EXTRA * scale;
	float availableWidth = ImGui::GetFontSize() * 16;

	// Custom style for filter with icon space
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(iconSpace, ThemeManager::Constants::SEARCH_INPUT_FRAME_PADDING_Y * scale));
	colorFilter.Draw("Filter colors", availableWidth);
	ImGui::PopStyleVar();

	// Draw search icon
	const ImVec2 filterMin = ImGui::GetItemRectMin();
	const ImVec2 filterSize = ImGui::GetItemRectSize();
	ImVec2 iconPos = ImVec2(filterMin.x + ThemeManager::Constants::SEARCH_ICON_OFFSET_X * scale, filterMin.y + (filterSize.y - iconSize) * 0.5f);
	Util::DrawSearchIcon(iconPos, iconSize, ThemeManager::Constants::SEARCH_ICON_ALPHA);

	ImGui::Spacing();

	// Background & Text
	if (colorFilter.PassFilter("Background"))
		ColorEditWithTooltip("Background", themeSettings.Palette.Background, "Base window surface color.");
	if (colorFilter.PassFilter("Text"))
		ColorEditWithTooltip("Text", themeSettings.Palette.Text, "Primary text color.");

	MenuUI::SectionPanelScope::CloseCurrent();
	if (ImGui::TreeNodeEx("Borders & Separators")) {
		if (colorFilter.PassFilter("Window Border"))
			ColorEditWithTooltip("Window Border", themeSettings.Palette.WindowBorder, "Outer window border color.");
		if (colorFilter.PassFilter("Control Background"))
			ColorEditWithTooltip("Control Background", themeSettings.Palette.FrameBorder, "Base background for sliders, checkboxes, inputs, and other framed controls.");
		if (colorFilter.PassFilter("Separator Line"))
			ColorEditWithTooltip("Separator Line", themeSettings.Palette.Separator, "Divider and table border color.");
		if (colorFilter.PassFilter("Resize Grip"))
			ColorEditWithTooltip("Resize Grip", themeSettings.Palette.ResizeGrip, "Window resize handle color.");
		ImGui::TreePop();
	}

	MenuUI::SectionPanelScope::CloseCurrent();
	if (ImGui::TreeNodeEx("Feature Headings")) {
		if (colorFilter.PassFilter("Feature Heading"))
			ColorEditWithTooltip("Feature Heading", themeSettings.FeatureHeading.ColorDefault, "Default section and feature heading color.");
		if (colorFilter.PassFilter("Feature Heading Hovered"))
			ColorEditWithTooltip("Feature Heading Hovered", themeSettings.FeatureHeading.ColorHovered, "Heading color while hovered.");
		if (colorFilter.PassFilter("Minimized Transparency")) {
			Util::Widgets::SliderFloat("Minimized Transparency", &themeSettings.FeatureHeading.MinimizedFactor, 0.0f, 1.0f, "%.2f");
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Alpha multiplier used when a heading is minimized.");
			}
		}
		ImGui::TreePop();
	}

	MenuUI::SectionPanelScope::CloseCurrent();
	if (ImGui::TreeNodeEx("Status")) {
		if (colorFilter.PassFilter("Disabled"))
			ColorEditWithTooltip("Disabled", themeSettings.StatusPalette.Disable, "Inactive and unavailable controls.");
		if (colorFilter.PassFilter("Error"))
			ColorEditWithTooltip("Error", themeSettings.StatusPalette.Error, "Destructive action accents and negative performance metrics. Error messages use magenta.");
		if (colorFilter.PassFilter("Warning"))
			ColorEditWithTooltip("Warning", themeSettings.StatusPalette.Warning, "Cautionary action accents and secondary accents. Warning messages use magenta.");
		if (colorFilter.PassFilter("Restart Needed"))
			ColorEditWithTooltip("Restart Needed", themeSettings.StatusPalette.RestartNeeded, "Feature states that require restart or reload.");
		if (colorFilter.PassFilter("Current Hotkey"))
			ColorEditWithTooltip("Current Hotkey", themeSettings.StatusPalette.CurrentHotkey, "Currently selected hotkey highlight.");
		if (colorFilter.PassFilter("Success"))
			ColorEditWithTooltip("Success", themeSettings.StatusPalette.SuccessColor, "Successful and positive actions.");
		if (colorFilter.PassFilter("Info"))
			ColorEditWithTooltip("Info", themeSettings.StatusPalette.InfoColor, "Informational accents and primary UI highlights.");
		ImGui::TreePop();
	}

	MenuUI::SectionPanelScope::CloseCurrent();
	const bool fullPalette = ImGui::TreeNode("Full Palette");
	Util::AddTooltip("Advanced fallback colors for ImGui elements that are not driven by the semantic palette above.");
	if (fullPalette) {
		for (int i = 0; i < ImGuiCol_COUNT; i++) {
			const char* friendlyName = GetFriendlyColorName(i);
			if (!colorFilter.PassFilter(friendlyName))
				continue;
			Util::Widgets::ColorEdit4(friendlyName, (float*)&colors[i], ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf);
		}
		ImGui::TreePop();
	}
}

void SettingsTabRenderer::RenderCaptureShortcuts()
{
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Capture");
	DrawRenderDocShortcut();
}

void SettingsTabRenderer::DrawRenderDocShortcut()
{
	DrawReadOnlyKeybinding(
		"RenderDoc capture:",
		"F12",
		"Captures the configured frame count when RenderDoc is ready. F12 is always reserved for RenderDoc. Print Screen is the default screenshot shortcut; other actions can use another key or a modifier combination.");
}

void SettingsTabRenderer::RenderDeveloperShortcuts()
{
	auto& menu = *globals::menu;
	auto& settings = menu.GetSettings();
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Developer shortcuts");
	Util::InputComboWidget("CSX Editor Toggle Key:", settings.CSEditorToggleKey, menu.settingCSEditorToggleKey, "Change##CSEditorToggle");
	Util::InputComboWidget("Shader Block Previous Key:", settings.ShaderBlockPrevKey, menu.settingShaderBlockPrevKey, "Change##shaderPrev");
	Util::InputComboWidget("Shader Block Next Key:", settings.ShaderBlockNextKey, menu.settingShaderBlockNextKey, "Change##shaderNext");
}
