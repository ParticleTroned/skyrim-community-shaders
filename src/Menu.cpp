#include "Menu.h"
#include "FeatureSettingsScope.h"
#include "Presets/LookProfileState.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/UIPreferences.h"

#ifndef DIRECTINPUT_VERSION
#	define DIRECTINPUT_VERSION 0x0800
#endif
#include <algorithm>
#include <cmath>
#include <cstring>
#include <dinput.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <iomanip>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "Deferred.h"
#include "Feature.h"
#include "FeatureIssues.h"
#include "FeatureVersions.h"
#include "Features/RenderDoc.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Menu/AdvancedSettingsRenderer.h"
#include "Menu/BackgroundBlur.h"
#include "Menu/DevBenchViewport.h"
#include "Menu/FeatureListRenderer.h"
#include "Menu/FeaturePresets.h"
#include "Menu/Fonts.h"
#include "Menu/HomePageRenderer.h"
#include "Menu/IconLoader.h"
#include "Menu/Layout.h"
#include "Menu/MenuHeaderRenderer.h"
#include "Menu/OverlayRenderer.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/RenderDocShortcut.h"
#include "Menu/ScreenshotShortcut.h"
#include "Menu/SettingsSearch.h"
#include "Menu/SettingsTabRenderer.h"
#include "Menu/StartupMemoryWarning.h"
#include "Menu/ThemeManager.h"
#include "Plugin.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/SystemMemory.h"
#include "Utils/UI.h"

#include "CSEditor/EditorWindow.h"
#include "Features/CSEditor.h"
#include "Features/LightLimitFix/ParticleLights.h"
#include "Features/PerformanceOverlay.h"
#include "Features/PerformanceOverlay/ABTesting/ABTestAggregator.h"
#include "Features/PerformanceOverlay/ABTesting/ABTesting.h"
#include "Features/ScreenshotFeature.h"
#include "Features/VR.h"
#include "Features/VR/MenuPositioningPolicy.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings::PaletteColors,
	Background,
	Text,
	WindowBorder,
	FrameBorder,
	Separator,
	ResizeGrip)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings::StatusPaletteColors,
	Disable,
	Error,
	Warning,
	RestartNeeded,
	CurrentHotkey,
	SuccessColor,
	InfoColor)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings::FeatureHeadingColors,
	ColorDefault,
	ColorHovered,
	MinimizedFactor,
	FeatureTitleScale)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings::ScrollbarOpacitySettings,
	Background,
	Thumb,
	ThumbHovered,
	ThumbActive)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings::FontRoleSettings,
	Family,
	Style,
	File,
	SizeScale)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ImGuiStyle,
	Alpha,
	DisabledAlpha,
	WindowPadding,
	WindowRounding,
	WindowBorderSize,
	WindowMinSize,
	ChildRounding,
	ChildBorderSize,
	PopupRounding,
	PopupBorderSize,
	FramePadding,
	FrameRounding,
	FrameBorderSize,
	ItemSpacing,
	ItemInnerSpacing,
	CellPadding,
	IndentSpacing,
	ColumnsMinSpacing,
	ScrollbarSize,
	ScrollbarRounding,
	GrabMinSize,
	GrabRounding,
	LogSliderDeadzone,
	ImageRounding,
	ImageBorderSize,
	TabRounding,
	TabBorderSize,
	TabCloseButtonMinWidthSelected,
	TabCloseButtonMinWidthUnselected,
	TabBarBorderSize,
	TabBarOverlineSize,
	TableAngledHeadersAngle,
	TableAngledHeadersTextAlign,
	TreeLinesSize,
	TreeLinesRounding,
	DragDropTargetRounding,
	DragDropTargetBorderSize,
	DragDropTargetPadding,
	ColorMarkerSize,
	ColorButtonPosition,
	ButtonTextAlign,
	SelectableTextAlign,
	SeparatorTextBorderSize,
	SeparatorTextAlign,
	SeparatorTextPadding,
	DockingSeparatorSize,
	MouseCursorScale)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::ThemeSettings,
	FontSize,
	FontName,
	GlobalScale,
	FontRoles,
	UseSimplePalette,
	ShowActionIcons,
	UseMonochromeIcons,
	UseMonochromeLogo,
	ShowFooter,
	TooltipHoverDelay,
	BackgroundBlurEnabled,
	SurfaceOpacity,
	ScrollbarOpacity,
	Palette,
	StatusPalette,
	FeatureHeading,
	Style)

// Keyboard bindings use the shared legacy-aware loader and explicit save path.
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Menu::Settings,
	EnableShaderBlocking,
	FirstTimeSetupCompleted,
	SkipClearCacheConfirmation,
	SmartClearShaderCacheDefault,
	BackgroundShaderCompilationOnBoot,
	ShowCompilationHUDInVR,
	AutoHideFeatureList,
	HideOverviewTabs,
	SkipConstraintWarning,
	RequireShiftToDock,
	UseResolutionFont,
	GlobalScale,
	SelectedThemePreset)

bool IsEnabled = false;

namespace
{
	constexpr std::uint64_t kBytesPerGiB = 1024ull * 1024ull * 1024ull;

	double BytesToGiB(std::uint64_t a_bytes) noexcept
	{
		return static_cast<double>(a_bytes) / static_cast<double>(kBytesPerGiB);
	}

	constexpr const char* SHOW_COMPILATION_HUD_IN_VR_SETTING_KEY = "ShowCompilationHUDInVR";
	constexpr const char* LEGACY_HIDE_COMPILATION_HUD_IN_VR_SETTING_KEY = "HideCompilationHUDInVR";

	struct SettingsWindowLayout
	{
		ImVec2 center;
		ImVec2 size;
		bool constrainedByTopStatusWindow = false;
	};

	float GetVRMenuSafePadding()
	{
		return std::max(2.0f, ThemeManager::Constants::OVERLAY_WINDOW_POSITION * Util::GetUIScale() * 0.5f);
	}

	bool ClampSettingsWindowToCanvas(ImVec2& a_center, ImVec2& a_size, const SettingsWindowLayout& a_fallback)
	{
		const auto* viewport = ImGui::GetMainViewport();
		if (!viewport || !std::isfinite(viewport->WorkSize.x) || !std::isfinite(viewport->WorkSize.y) ||
			viewport->WorkSize.x <= 0 || viewport->WorkSize.y <= 0)
			return false;

		const float padding = MenuUI::Layout::CanvasPadding;
		ImVec2 minimum{ viewport->WorkPos.x + padding, viewport->WorkPos.y + padding };
		const float bottom = viewport->WorkPos.y + viewport->WorkSize.y - padding;
		if (a_fallback.constrainedByTopStatusWindow)
			minimum.y = std::clamp(a_fallback.center.y - a_fallback.size.y * .5f, minimum.y, std::max(minimum.y, bottom - 1));
		const ImVec2 span{ std::max(1.0f, viewport->WorkSize.x - padding * 2), std::max(1.0f, bottom - minimum.y) };
		auto minimumSize = MenuUI::Layout::MinimumSize(ImGui::GetFontSize(), span, ImGui::GetStyle().WindowMinSize);
		if (a_fallback.constrainedByTopStatusWindow)
			minimumSize.y = std::min(minimumSize.y, a_fallback.size.y);
		return MenuUI::Layout::FitWindow(a_center, a_size, minimum, span,
			a_fallback.center, a_fallback.size, minimumSize);
	}

	float GetVRSettingsWindowAspect()
	{
		switch (globals::features::vr.GetEffectiveMenuAttachMode()) {
		case VR::Settings::OverlayAttachMode::ControllerOnly:
			return VR::Config::kOverlayAspect;
		default:
			return VR::Config::kHMDMenuAspect;
		}
	}

	ImVec2 FitSizeToAspect(ImVec2 a_availableSize, float a_heightOverWidth)
	{
		a_availableSize.x = std::max(a_availableSize.x, 1.0f);
		a_availableSize.y = std::max(a_availableSize.y, 1.0f);
		a_heightOverWidth = std::isfinite(a_heightOverWidth) && a_heightOverWidth > 0.0f ? a_heightOverWidth : 1.0f;

		float width = a_availableSize.x;
		float height = width * a_heightOverWidth;
		if (height > a_availableSize.y) {
			height = a_availableSize.y;
			width = height / a_heightOverWidth;
		}

		return ImVec2(width, height);
	}

	SettingsWindowLayout GetDefaultSettingsWindowLayout()
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		if (!viewport) {
			return {
				.center = ImVec2(0.0f, 0.0f),
				.size = ImVec2(1.0f, 1.0f)
			};
		}

		const ImVec2 viewportSize = viewport->Size;
		if (REL::Module::IsVR()) {
			const float safePadding = GetVRMenuSafePadding();
			ImVec2 availableMin(
				viewport->WorkPos.x + safePadding,
				viewport->WorkPos.y + safePadding);
			ImVec2 availableMax(
				viewport->WorkPos.x + viewport->WorkSize.x - safePadding,
				viewport->WorkPos.y + viewport->WorkSize.y - safePadding);
			if (availableMax.x <= availableMin.x || availableMax.y <= availableMin.y) {
				return {
					.center = ImVec2(0.0f, 0.0f),
					.size = ImVec2(1.0f, 1.0f)
				};
			}

			float topStatusLeft = availableMin.x;
			const bool constrainedByTopStatusWindow = OverlayRenderer::ExcludeTopStatusWindowsFromLayout(availableMin, availableMax, topStatusLeft);
			availableMin.y = std::min(availableMin.y, availableMax.y);

			const ImVec2 availableSpan(
				std::max(availableMax.x - availableMin.x, 0.0f),
				std::max(availableMax.y - availableMin.y, 0.0f));
			const ImVec2 size = FitSizeToAspect(availableSpan, GetVRSettingsWindowAspect());
			const float centeredLeft = (availableMin.x + availableMax.x - size.x) * 0.5f;
			const float maxLeft = std::max(availableMin.x, availableMax.x - size.x);
			const float left = constrainedByTopStatusWindow ?
			                       std::clamp(topStatusLeft, availableMin.x, maxLeft) :
			                       std::clamp(centeredLeft, availableMin.x, maxLeft);
			return {
				.center = ImVec2(left + size.x * 0.5f, (availableMin.y + availableMax.y) * 0.5f),
				.size = size,
				.constrainedByTopStatusWindow = constrainedByTopStatusWindow
			};
		}

		auto center = Util::GetNativeViewportSizeScaled(0.5f);
		ImVec2 size(viewportSize.x * 0.8f, viewportSize.y * 0.8f);
		ImVec2 availableMin(viewport->WorkPos.x, viewport->WorkPos.y);
		const ImVec2 availableMax(viewport->WorkPos.x + viewport->WorkSize.x,
			viewport->WorkPos.y + viewport->WorkSize.y - MenuUI::Layout::CanvasPadding);
		float statusLeft = availableMin.x;
		const bool constrained = OverlayRenderer::ExcludeTopStatusWindowsFromLayout(availableMin, availableMax, statusLeft);
		const float top = std::max(center.y - size.y * .5f, availableMin.y);
		center.y = top + size.y * .5f;
		MenuUI::Layout::FitHeightToBottom(center, size, std::max(top + 1.0f, availableMax.y));
		return { center, size, constrained };
	}
}

// Pad FontRoles JSON array with defaults if shorter than FontRole::Count.
// Prevents deserialization failure when loading old settings with fewer font roles.
static void SanitizeFontRolesJson(json& themeJson)
{
	if (!themeJson.contains("FontRoles") || !themeJson["FontRoles"].is_array())
		return;

	auto& fontRoles = themeJson["FontRoles"];
	const size_t expected = static_cast<size_t>(Menu::FontRole::Count);

	if (fontRoles.size() < expected) {
		auto defaults = Menu::ThemeSettings{}.FontRoles;
		for (size_t i = fontRoles.size(); i < expected; ++i) {
			fontRoles.push_back(defaults[i]);
		}
	}
}

// Serialize palette as named color map. Resilient to ImGui enum reordering.
void Menu::PaletteToJson(json& themeJson, const std::array<ImVec4, ImGuiCol_COUNT>& palette)
{
	json colors = json::object();
	for (int i = 0; i < ImGuiCol_COUNT; i++)
		colors[ImGui::GetStyleColorName(i)] = palette[i];
	themeJson["Colors"] = colors;
}

// Deserialize palette from named color map (preferred) or legacy positional array.
void Menu::PaletteFromJson(const json& themeJson, std::array<ImVec4, ImGuiCol_COUNT>& palette)
{
	ThemeSettings defaults;
	palette = defaults.FullPalette;

	auto loadVec4 = [](const json& c) -> ImVec4 {
		if (c.is_array() && c.size() >= 4)
			return c.get<ImVec4>();
		return ImVec4(0, 0, 0, 0);
	};

	if (themeJson.contains("Colors") && themeJson["Colors"].is_object()) {
		// Named color map: look up each color by ImGui's style color name
		const auto& colors = themeJson["Colors"];
		for (int i = 0; i < ImGuiCol_COUNT; i++) {
			const char* name = ImGui::GetStyleColorName(i);
			if (colors.contains(name) && colors[name].is_array())
				palette[i] = loadVec4(colors[name]);
		}
	} else if (themeJson.contains("FullPalette") && themeJson["FullPalette"].is_array()) {
		// Legacy positional array
		const auto& arr = themeJson["FullPalette"];

		if (arr.size() == 55) {
			// Migrate from ImGui 1.90 (55 entries) to 1.92+ (62 entries).
			// Tab/TabHovered swapped, 7 new slots inserted mid-enum.
			for (int i = 0; i <= 32; i++)
				palette[i] = loadVec4(arr[i]);
			// [33] InputTextCursor: stays default
			palette[34] = loadVec4(arr[34]);  // old TabHovered â†’ TabHovered
			palette[35] = loadVec4(arr[33]);  // old Tab â†’ Tab (swapped)
			palette[36] = loadVec4(arr[35]);  // old TabActive â†’ TabSelected
			// [37] TabSelectedOverline: stays default
			palette[38] = loadVec4(arr[36]);  // old TabUnfocused â†’ TabDimmed
			palette[39] = loadVec4(arr[37]);  // old TabUnfocusedActive â†’ TabDimmedSelected
			// [40] TabDimmedSelectedOverline: stays default
			for (int i = 38; i <= 48; i++)
				palette[i + 3] = loadVec4(arr[i]);
			// [52] TextLink: stays default
			palette[53] = loadVec4(arr[49]);  // TextSelectedBg
			// [54] TreeLines: stays default
			palette[55] = loadVec4(arr[50]);  // DragDropTarget
			// [56] DragDropTargetBg: stays default
			// [57] UnsavedMarker: stays default
			for (int i = 51; i <= 54; i++)
				palette[i + 7] = loadVec4(arr[i]);
		} else {
			// Direct positional load (matching or close size)
			size_t count = std::min(arr.size(), static_cast<size_t>(ImGuiCol_COUNT));
			for (size_t i = 0; i < count; i++)
				palette[i] = loadVec4(arr[i]);
		}
	}
}

std::optional<Menu::FontRole> Menu::ResolveFontRole(std::string_view key)
{
	for (size_t i = 0; i < FontRoleDescriptors.size(); ++i) {
		if (FontRoleDescriptors[i].key == key) {
			return static_cast<FontRole>(i);
		}
	}
	return std::nullopt;
}

std::string Menu::BuildFontSignature(float baseFontSize) const
{
	return MenuFonts::BuildFontSignature(settings.Theme, baseFontSize);
}

const Menu::ThemeSettings::FontRoleSettings& Menu::GetDefaultFontRole(FontRole role)
{
	return MenuFonts::GetDefaultRole(role);
}

Menu::~Menu()
{  // Release icon textures if loaded
	uiIcons.saveSettings.Release();
	uiIcons.loadSettings.Release();
	uiIcons.deleteSettings.Release();
	uiIcons.clearCache.Release();
	uiIcons.logo.Release();
	uiIcons.featureSettingRevert.Release();
	uiIcons.applyToGame.Release();
	uiIcons.pauseTime.Release();
	uiIcons.undo.Release();
	uiIcons.discord.Release();
	uiIcons.characters.Release();
	uiIcons.display.Release();
	uiIcons.foliage.Release();
	uiIcons.lighting.Release();
	uiIcons.sky.Release();
	uiIcons.landscape.Release();
	uiIcons.water.Release();
	uiIcons.debug.Release();
	uiIcons.materials.Release();
	uiIcons.postProcessing.Release();
	uiIcons.freeCamera.Release();
	uiIcons.playMode.Release();
	uiIcons.search.Release();

	// Clean up blur resources
	BackgroundBlur::Cleanup();

	if (!initialized)
		return;

	ImGui_ImplDX11_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();
	dxgiAdapter3 = nullptr;
}

void Menu::LoadHotkeys(json& a_json)
{
	if (!a_json.contains("CSEditorToggleKey") && a_json.contains("WeatherEditorToggleKey"))
		a_json["CSEditorToggleKey"] = a_json["WeatherEditorToggleKey"];

	const auto loadComboList = [](const json& source, const char* keyName, std::vector<InputCombo>& target) {
		const auto value = source.find(keyName);
		if (value == source.end())
			return;
		try {
			if (!value->is_number_integer() && !value->is_array())
				throw std::invalid_argument("expected a key code or key array");
			std::vector<InputCombo> parsed;
			InputCombo::ComboList::from_json(*value, parsed);
			target = std::move(parsed);
		} catch (const std::exception& e) {
			logger::warn("Failed to load combo list '{}': {}, keeping previous binding", keyName, e.what());
		}
	};
	loadComboList(a_json, "ToggleKey", settings.ToggleKey);
	loadComboList(a_json, "SkipCompilationKey", settings.SkipCompilationKey);
	loadComboList(a_json, "EffectToggleKey", settings.EffectToggleKey);
	loadComboList(a_json, "NeuralRenderingToggleKey", settings.NeuralRenderingToggleKey);
	loadComboList(a_json, "OverlayToggleKey", settings.OverlayToggleKey);
	loadComboList(a_json, "ShaderBlockPrevKey", settings.ShaderBlockPrevKey);
	loadComboList(a_json, "ShaderBlockNextKey", settings.ShaderBlockNextKey);
	loadComboList(a_json, "CSEditorToggleKey", settings.CSEditorToggleKey);
	loadComboList(a_json, "ScreenshotKey", settings.ScreenshotKey);
	ClearHotkeyBindingError();
}

void Menu::Load(json& o_json, bool loadTheme)
{
	RequestThemeDirtyCheck();
	// Store current Theme state before loading config
	auto currentTheme = settings.Theme;

	settings = o_json;

	// The legacy negative toggle never routed compilation status to the HMD in
	// either state. Do not reinterpret its saved value as consent to show a new
	// headset overlay; existing users must explicitly opt in with the new key.
	if (!o_json.contains(SHOW_COMPILATION_HUD_IN_VR_SETTING_KEY) &&
		o_json.contains(LEGACY_HIDE_COMPILATION_HUD_IN_VR_SETTING_KEY)) {
		settings.ShowCompilationHUDInVR = false;
	}

	// Embedded themes use the validated loader independently of other settings.
	settings.Theme = currentTheme;

	LoadHotkeys(o_json);

	// A valid embedded theme takes precedence over first-run defaults.
	const bool hasLegacyTheme = loadTheme && settings.SelectedThemePreset.empty() && LoadTheme(o_json);
	if (hasLegacyTheme) {
		pendingFontReload = pendingIconReload = true;
		logger::info("Loaded legacy Theme data from config (no SelectedThemePreset)");
	}

	// Apply Default Dark theme on first launch if no theme is selected
	if (loadTheme && !settings.FirstTimeSetupCompleted && settings.SelectedThemePreset.empty() && !hasLegacyTheme) {
		// Ensure default themes are created/available
		CreateDefaultThemes();

		// Load the Default Dark theme and mark it as selected to prevent override
		if (LoadThemePreset("Default")) {
			settings.SelectedThemePreset = "Default";  // Mark as selected to prevent State::LoadTheme override
			logger::info("Applied Default Dark theme on first launch");
		} else {
			logger::warn("Failed to load Default Dark theme on first launch");
		}
	} else if (loadTheme && !settings.SelectedThemePreset.empty()) {
		// Load the previously selected theme preset (including custom themes)
		if (LoadThemePreset(settings.SelectedThemePreset)) {
			logger::info("Loaded saved theme preset: {}", settings.SelectedThemePreset);
		} else {
			logger::warn("Failed to load saved theme preset '{}', falling back to Default", settings.SelectedThemePreset);
			if (LoadThemePreset("Default")) {
				settings.SelectedThemePreset = "Default";
			}
		}
	}

	// Older configurations keep zoom in the selected or embedded theme.
	settings.GlobalScale = MenuUI::Layout::SanitizeGlobalScale(
		o_json.contains("GlobalScale") ? settings.GlobalScale : settings.Theme.GlobalScale);

	if (settings.BackgroundShaderCompilationOnBoot)
		globals::shaderCache->SetBackgroundCompilation(true);
}

void Menu::Save(json& o_json)
{
	const auto& bodyFont = settings.Theme.FontRoles[static_cast<size_t>(FontRole::Body)].File;
	if (settings.Theme.FontName != bodyFont) {
		RequestThemeDirtyCheck();
		settings.Theme.FontName = bodyFont;
	}

	o_json = settings;

	// An unnamed theme has no preset file; retain its validated saved baseline.
	if (settings.SelectedThemePreset.empty() && !savedThemeSnapshot.is_null())
		o_json["Theme"] = savedThemeSnapshot;

	// Manually save input combos using the smart serializer
	InputCombo::ComboList::to_json(o_json["ToggleKey"], settings.ToggleKey);
	InputCombo::ComboList::to_json(o_json["SkipCompilationKey"], settings.SkipCompilationKey);
	InputCombo::ComboList::to_json(o_json["EffectToggleKey"], settings.EffectToggleKey);
	InputCombo::ComboList::to_json(o_json["NeuralRenderingToggleKey"], settings.NeuralRenderingToggleKey);
	InputCombo::ComboList::to_json(o_json["OverlayToggleKey"], settings.OverlayToggleKey);
	InputCombo::ComboList::to_json(o_json["ShaderBlockPrevKey"], settings.ShaderBlockPrevKey);
	InputCombo::ComboList::to_json(o_json["ShaderBlockNextKey"], settings.ShaderBlockNextKey);
	InputCombo::ComboList::to_json(o_json["CSEditorToggleKey"], settings.CSEditorToggleKey);
	InputCombo::ComboList::to_json(o_json["ScreenshotKey"], settings.ScreenshotKey);
}

bool Menu::CaptureCurrentSettingsSnapshot(json& a_snapshot)
{
	if (!globals::state)
		return false;

	try {
		a_snapshot = json::object();
		globals::state->SaveToJson(a_snapshot, false);
		return true;
	} catch (const std::exception& e) {
		logger::warn("Could not capture current settings for unsaved-change detection: {}", e.what());
	} catch (...) {
		logger::warn("Could not capture current settings for unsaved-change detection due to an unknown error");
	}
	return false;
}

bool Menu::EnsureSettingsDirtyBaseline()
{
	if (settingsDirtyBaselineInitialized)
		return true;

	json snapshot;
	if (!CaptureCurrentSettingsSnapshot(snapshot))
		return false;

	settingsDirtyBaseline = std::move(snapshot);
	settingsDirtyBaselineInitialized = true;
	settingsDirty = false;
	dirtySettingsSections.clear();
	return true;
}

void Menu::ResetSettingsDirtyState()
{
	pendingUIPreferences.clear();
	settingsDirtyBaseline = json::object();
	settingsDirtyBaselineInitialized = false;
	settingsDirty = false;
	dirtySettingsSections.clear();
	settingsDirtyCheckRequested = false;
	ClearSettingsSaveResult();
}

void Menu::ReportSettingsSaveResult(bool a_success, std::string a_message)
{
	settingsSaveMessage = std::move(a_message);
	settingsSaveMessageIsError = !a_success;
}

void Menu::ClearSettingsSaveResult()
{
	settingsSaveMessage.clear();
	settingsSaveMessageIsError = false;
}

void Menu::AcceptSavedProfileMetadata(const json& a_settings)
{
	if (settingsDirtyBaselineInitialized && a_settings.contains("Presets"))
		settingsDirtyBaseline["Presets"] = a_settings.at("Presets");
}

void Menu::AcceptCurrentFeatureSettingsAsClean(const std::string& a_featureSettingsName)
{
	if (a_featureSettingsName.empty() || !EnsureSettingsDirtyBaseline())
		return;

	json currentSettings;
	if (!CaptureCurrentSettingsSnapshot(currentSettings))
		return;

	FeatureSettingsScope::Copy(settingsDirtyBaseline, currentSettings, a_featureSettingsName);
	for (auto* feature : Feature::GetFeatureList())
		if (feature->GetName() == a_featureSettingsName)
			Presets::CopyFeatureProfileState(settingsDirtyBaseline, currentSettings, feature->GetShortName(), feature->GetName());
	if (a_featureSettingsName == "Performance Overlay")
		pendingUIPreferences.erase(a_featureSettingsName);
	UpdateDirtySettingsSections(currentSettings);
	settingsDirty = !dirtySettingsSections.empty();
	if (pendingUIPreferences.empty())
		ClearSettingsSaveResult();
}

bool Menu::SaveFirstTimeSetup()
{
	std::string error;
	try {
		json setup{ { "FirstTimeSetupCompleted", true } };
		InputCombo::ComboList::to_json(setup["ToggleKey"], settings.ToggleKey);
		InputCombo::ComboList::to_json(setup["CSEditorToggleKey"], settings.CSEditorToggleKey);

		// Prepare the narrow baseline update before committing anything to disk.
		json savedBaseline;
		if (settingsDirtyBaselineInitialized) {
			savedBaseline = settingsDirtyBaseline;
			savedBaseline["Menu"].update(setup);
		}
		if (globals::state->SaveFirstTimeSetupSettings(setup, error)) {
			settings.FirstTimeSetupCompleted = true;
			if (settingsDirtyBaselineInitialized)
				settingsDirtyBaseline.swap(savedBaseline);
			RequestSettingsDirtyCheck();
			ClearSettingsSaveResult();
			return true;
		}
	} catch (const std::exception& exception) {
		error = exception.what();
	} catch (...) {
		error = "An unknown error prevented saving setup settings.";
	}
	logger::warn("First-time setup was not saved: {}", error);
	ReportSettingsSaveResult(false, "Setup was not saved: " + error + " Correct the problem and try again.");
	return false;
}

bool Menu::CopySavedFeatureSettings(const std::string& a_name, json& a_settings)
{
	if (!EnsureSettingsDirtyBaseline())
		return false;
	const auto saved = settingsDirtyBaseline.find(a_name);
	if (saved == settingsDirtyBaseline.end() || !saved->is_object())
		return false;
	a_settings = json::object();
	FeatureSettingsScope::Copy(a_settings, settingsDirtyBaseline, a_name);
	return true;
}

void Menu::CaptureFeatureMenuSettings(const std::string& a_name, json& a_settings) const
{
	const json selections = { { "Performance Selection", { { "features", MenuUI::FeaturePresets::Save() } } } };
	FeatureSettingsScope::CopyPresetSelection(a_settings, selections, a_name);
	if (a_name == FeatureSettingsScope::kScreenshot)
		InputCombo::ComboList::to_json(a_settings["Menu"][FeatureSettingsScope::kScreenshotKey], settings.ScreenshotKey);
}

void Menu::ApplyFeatureMenuSettings(const std::string& a_name, const json* a_settings)
{
	if (a_settings)
		for (auto* feature : Feature::GetFeatureList())
			if (feature->GetName() == a_name)
				MenuUI::FeaturePresets::LoadFeature(*feature, *a_settings);
	if (a_name != FeatureSettingsScope::kScreenshot)
		return;
	auto shortcut = Settings{}.ScreenshotKey;
	if (a_settings) {
		const auto* value = FeatureSettingsScope::ScreenshotShortcut(*a_settings);
		if (!value)
			throw std::runtime_error("The saved Screenshot shortcut is unavailable.");
		InputCombo::ComboList::from_json(*value, shortcut);
	}
	settings.ScreenshotKey = std::move(shortcut);
	settingScreenshotKey = false;
	ClearHotkeyBindingError();
}

void Menu::UpdateDirtySettingsSections(const json& currentSettings)
{
	dirtySettingsSections.clear();
	for (const auto& [name, value] : currentSettings.items()) {
		const auto saved = settingsDirtyBaseline.find(name);
		if (FeatureSettingsScope::IsWaterMeshScope(name, name) && saved != settingsDirtyBaseline.end()) {
			if (FeatureSettingsScope::MergeSection(name, name, json::object(), value) !=
				FeatureSettingsScope::MergeSection(name, name, json::object(), *saved))
				dirtySettingsSections.insert(name);
			continue;
		}
		if (saved == settingsDirtyBaseline.end() || !UIPreferences::SettingsEqual(name, value, *saved, pendingUIPreferences))
			dirtySettingsSections.insert(name);
	}
	for (const auto& [name, value] : settingsDirtyBaseline.items()) {
		(void)value;
		if (!currentSettings.contains(name))
			dirtySettingsSections.insert(name);
	}
	for (auto* feature : Feature::GetFeatureList())
		if (!FeatureSettingsScope::MenuSettingsEqual(currentSettings, settingsDirtyBaseline, feature->GetName()))
			dirtySettingsSections.emplace(feature->GetName());
	if (dirtySettingsSections.contains(FeatureSettingsScope::kReverseZ))
		dirtySettingsSections.emplace(FeatureSettingsScope::kVR);
}

void Menu::UpdateSettingsDirtyState()
{
	if (!settingsDirtyCheckRequested)
		return;

	settingsDirtyCheckRequested = false;
	if (!EnsureSettingsDirtyBaseline())
		return;

	json currentSettings;
	if (CaptureCurrentSettingsSnapshot(currentSettings)) {
		UpdateDirtySettingsSections(currentSettings);
		settingsDirty = !dirtySettingsSections.empty();
		if (settingsDirty && !settingsSaveMessageIsError)
			ClearSettingsSaveResult();
	}
}

bool Menu::LoadTheme(json& o_json)
{
	const auto theme = o_json.find("Theme");
	if (theme == o_json.end() || !theme->is_object())
		return false;

	try {
		auto themeJson = *theme;
		const bool hasFontRoles = themeJson.contains("FontRoles");
		SanitizeFontRolesJson(themeJson);
		auto candidate = themeJson.get<ThemeSettings>();
		PaletteFromJson(themeJson, candidate.FullPalette);
		MenuFonts::NormalizeFontRoles(candidate, hasFontRoles);
		candidate.GlobalScale = MenuUI::Layout::SanitizeGlobalScale(candidate.GlobalScale);

		auto& bodyRole = candidate.FontRoles[static_cast<size_t>(FontRole::Body)];
		if (!Util::ValidateFont(bodyRole.File)) {
			const auto& defaults = Menu::GetDefaultFontRole(FontRole::Body);
			logger::warn("Font '{}' not found, falling back to default font '{}'",
				bodyRole.File, defaults.File);
			bodyRole = defaults;
			candidate.FontName = defaults.File;
		}

		// Finish parsing and snapshot allocation before publishing the new theme.
		json snapshot = candidate;
		PaletteToJson(snapshot, candidate.FullPalette);
		settings.Theme = std::move(candidate);
		savedThemeSnapshot = std::move(snapshot);
		ResetThemeDirtyState();
		BackgroundBlur::SetEnabled(settings.Theme.BackgroundBlurEnabled);
		return true;
	} catch (const std::exception& e) {
		logger::warn("Error loading theme: {}", e.what());
		return false;
	}
}
void Menu::SaveTheme(json& o_json)
{
	RequestThemeDirtyCheck();
	settings.Theme.FontName = settings.Theme.FontRoles[static_cast<size_t>(FontRole::Body)].File;

	if (!Util::ValidateFont(settings.Theme.FontName)) {
		const auto& defaults = Menu::GetDefaultFontRole(FontRole::Body);
		logger::warn("Font '{}' not found during save, falling back to default font '{}'",
			settings.Theme.FontName, defaults.File);
		settings.Theme.FontRoles[static_cast<size_t>(FontRole::Body)] = defaults;
		settings.Theme.FontName = defaults.File;
	}

	o_json["Theme"] = CaptureThemeSnapshot();
}

std::function<void()> Menu::CaptureInterfaceRollback()
{
	return [this, previous = settings, themeBaseline = savedThemeSnapshot]() mutable {
		settings = std::move(previous);
		savedThemeSnapshot = std::move(themeBaseline);
		pendingFontReload = pendingIconReload = true;
		BackgroundBlur::SetEnabled(settings.Theme.BackgroundBlurEnabled);
		RequestThemeDirtyCheck();
		RequestSettingsDirtyCheck();
	};
}

json Menu::CaptureThemeSnapshot() const
{
	json snapshot = settings.Theme;
	PaletteToJson(snapshot, settings.Theme.FullPalette);
	return snapshot;
}

bool Menu::HasUnsavedTheme() const
{
	if (!themeDirtyCheckRequested.exchange(false))
		return themeDirty;

	try {
		themeDirty = savedThemeSnapshot.is_null() || CaptureThemeSnapshot() != savedThemeSnapshot;
		themeDirtyCheckFailed = false;
	} catch (const std::exception& e) {
		if (!themeDirtyCheckFailed)
			logger::warn("Could not check unsaved theme changes: {}", e.what());
		themeDirtyCheckFailed = true;
		themeDirty = true;
	}
	return themeDirty;
}

void Menu::ResetThemeDirtyState()
{
	themeDirty = false;
	themeDirtyCheckFailed = false;
	themeDirtyCheckRequested = false;
}

void Menu::AcceptCurrentThemeAsSaved()
{
	RequestThemeDirtyCheck();
	savedThemeSnapshot = CaptureThemeSnapshot();
	ResetThemeDirtyState();
}

std::vector<std::string> Menu::DiscoverThemes()
{
	auto themeManager = ThemeManager::GetSingleton();
	if (themeManager) {
		themeManager->DiscoverThemes();
		return themeManager->GetThemeNames();
	}
	return {};
}

bool Menu::LoadThemePreset(const std::string& themeName)
{
	if (themeName.empty()) {
		// Empty theme name means custom/user theme
		settings.SelectedThemePreset = "";
		return true;
	}

	auto themeManager = ThemeManager::GetSingleton();
	json themeSettings;

	if (themeManager->LoadTheme(themeName, themeSettings)) {
		try {
			std::string selectedTheme = themeName;
			json themeDocument = { { "Theme", std::move(themeSettings) } };
			if (!LoadTheme(themeDocument))
				return false;

			settings.SelectedThemePreset = std::move(selectedTheme);

			// Schedule deferred font reload if font has changed
			if (settings.Theme.FontName != cachedFontName) {
				pendingFontReload = true;
			}

			// Schedule deferred icon reload to apply theme-specific icon overrides
			pendingIconReload = true;

			RequestSettingsDirtyCheck();
			logger::info("Applied theme preset: {}", themeName);
			return true;
		} catch (const std::exception& e) {
			logger::warn("Error loading theme '{}': {}", themeName, e.what());
			return false;
		}
	} else {
		logger::warn("Failed to load theme preset: {}", themeName);
		return false;
	}
}

void Menu::CreateDefaultThemes()
{
	auto themeManager = ThemeManager::GetSingleton();
	themeManager->CreateDefaultThemeFiles();
}

void Menu::Init()
{
	// Setup Dear ImGui context
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();

	// A validated unnamed theme is already the user's selection before ImGui starts.
	if (!settings.SelectedThemePreset.empty() || savedThemeSnapshot.is_null()) {
		auto* themeManager = ThemeManager::GetSingleton();
		json defaultThemeSettings;
		bool loadedDefaultTheme = themeManager->LoadTheme("Default", defaultThemeSettings);
		if (loadedDefaultTheme) {
			json tempSettings;
			tempSettings["Theme"] = defaultThemeSettings;
			loadedDefaultTheme = LoadTheme(tempSettings);
		}
		if (loadedDefaultTheme) {
			logger::info("Applied Default.json theme immediately after ImGui context creation");
		} else {
			logger::warn("Could not load Default.json theme - trying direct force application");
			ThemeManager::ForceApplyDefaultTheme();
		}
	}

	// Re-apply user-selected preset after defaults are applied (covers Default and custom)
	if (!settings.SelectedThemePreset.empty()) {
		auto themeManagerSingleton = ThemeManager::GetSingleton();
		if (themeManagerSingleton && !themeManagerSingleton->IsDiscovered()) {
			themeManagerSingleton->DiscoverThemes();
		}

		if (!LoadThemePreset(settings.SelectedThemePreset)) {
			logger::warn("Failed to re-apply preset '{}' during Menu::Init. Keeping Default.", settings.SelectedThemePreset);
		} else {
			logger::info("Re-applied preset '{}' during Menu::Init", settings.SelectedThemePreset);
		}
	}

	auto& imgui_io = ImGui::GetIO();
	imgui_io.ConfigFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_DockingEnable;
	// Skyrim provides frame-sized input batches; ImGui trickling can backlog high-rate device input.
	// Consume each complete batch at the next NewFrame to prevent stale input replay.
	imgui_io.ConfigInputTrickleEventQueue = false;
	imgui_io.ConfigDockingWithShift = settings.RequireShiftToDock;
	imgui_io.BackendFlags = ImGuiBackendFlags_HasMouseCursors | ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_HasGamepad;

	cachedIniPath = Util::PathHelpers::GetImGuiIniPath().string();
	imgui_io.IniFilename = cachedIniPath.c_str();

	// Register settings handler to persist display size for cross-session resolution change detection
	ImGuiSettingsHandler handler{};
	handler.TypeName = "CommunityShaders";
	handler.TypeHash = ImHashStr("CommunityShaders");
	handler.UserData = &lastDisplaySize;
	handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char*) -> void* { return (void*)1; };
	handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler* h, void*, const char* line) {
		float w, ht;
		if (sscanf(line, "DisplaySize=%f,%f", &w, &ht) == 2)
			*static_cast<float2*>(h->UserData) = { w, ht };
	};
	handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf) {
		auto& ds = ImGui::GetIO().DisplaySize;
		buf->appendf("[%s][Data]\nDisplaySize=%g,%g\n\n", h->TypeName, ds.x, ds.y);
	};
	ImGui::GetCurrentContext()->SettingsHandlers.push_back(handler);

	DXGI_SWAP_CHAIN_DESC desc{};
	globals::d3d::swapChain->GetDesc(&desc);

	// Setup Platform/Renderer backends
	ImGui_ImplWin32_Init(desc.OutputWindow);
	ImGui_ImplDX11_Init(globals::d3d::device, globals::d3d::context);

	ThemeManager::ReloadFont(*this, cachedFontSize);

	{
		winrt::com_ptr<IDXGIDevice> dxgiDevice;
		if (!FAILED(globals::d3d::device->QueryInterface(dxgiDevice.put()))) {
			winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
			if (!FAILED(dxgiDevice->GetAdapter(dxgiAdapter.put()))) {
				dxgiAdapter->QueryInterface(dxgiAdapter3.put());
			}
		}
	}
	// Load UI icons
	if (!Util::InitializeMenuIcons(this)) {
		logger::warn("Menu::Init() - Failed to load UI icons. Will fallback to text buttons");
	}

	// Initialize background blur system
	if (!BackgroundBlur::Initialize()) {
		logger::warn("Menu::Init() - Failed to initialize background blur system");
	}

	if (globals::features::vr.IsOpenVRCompatible()) {
		globals::features::vr.EnsureOverlayInitialized();
	}

	initialized = true;
}

/**
 * @brief Main UI rendering coordinator for the CSX menu
 *
 * This method serves as the primary entry point for rendering the entire menu interface.
 * It handles window setup, docking configuration, and delegates rendering to specialized
 * renderer components for better separation of concerns.
 *
 * The method manages:
 * - ImGui docking space and window positioning
 * - Focus change handling
 * - Dynamic window flags based on docking state
 * - Header, navigation tabs, and settings panels coordination
 */
void Menu::DrawSettings()
{
	EnsureSettingsDirtyBaseline();

	if (focusChanged) {
		OnFocusChanged();
		focusChanged = false;
	}

	// Apply theme styling with universal contrast enhancement
	ThemeManager::SetupImGuiStyle(*this);
	ImGui::GetIO().ConfigDockingWithShift = settings.RequireShiftToDock;

	const bool useOpenCompositeStableHeader =
		REL::Module::IsVR() &&
		globals::features::vr.openVRInfo.runtimeType == VRDetection::RuntimeType::OpenComposite;
	const bool useSteamVRWindowControls =
		REL::Module::IsVR() &&
		globals::features::vr.openVRInfo.isAvailable &&
		globals::features::vr.openVRInfo.runtimeType == VRDetection::RuntimeType::SteamVR;
	const bool vrMenuLayoutUnlocked = globals::features::vr.settings.UnlockMenuPositionAndSize;
	if (useSteamVRWindowControls) {
		ImGui::GetIO().ConfigDockingWithShift = false;
	}
	const ImGuiID mainDockSpaceId = OverlayRenderer::DrawMainDockSpace();

	auto baseTitle = std::string{ Plugin::MENU_TITLE };
	// Use ### to keep a stable window ID regardless of build suffix, preserving docking state
	auto title = std::format("{}###CommunityShaders", baseTitle);

	// Check if this will be docked (we need to peek at the docking state)
	static bool wasDocked = false;
	bool willBeDocked = wasDocked;

	const auto layoutCond = resetLayout ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
	const SettingsWindowLayout defaultWindowLayout = GetDefaultSettingsWindowLayout();
	const ImVec2 defaultWindowPos = defaultWindowLayout.center;
	const ImVec2 defaultWindowSize = defaultWindowLayout.size;
	const ImVec2 centeredPivot(0.5f, 0.5f);
	ImVec2 windowPos = defaultWindowPos;
	ImVec2 windowSizeForOverlap = defaultWindowSize;
	if (auto* menuWin = ImGui::FindWindowByName(title.c_str())) {
		willBeDocked = menuWin->DockIsActive;
		if (menuWin->Size.x > 0.0f && menuWin->Size.y > 0.0f) {
			windowPos = ImVec2(menuWin->Pos.x + menuWin->Size.x * centeredPivot.x, menuWin->Pos.y + menuWin->Size.y * centeredPivot.y);
			windowSizeForOverlap = menuWin->Size;
		}
	}

	if (resetLayout) {
		windowPos = defaultWindowPos;
		windowSizeForOverlap = defaultWindowSize;
	}

	static bool menuWasOffsetForTopStatusWindow = false;
	static bool vrTopStatusWindowLayoutWasActive = false;
	static ImVec2 preTopStatusWindowPos;
	static ImVec2 preTopStatusWindowSize;
	bool restoreAfterTopStatusWindow = false;
	bool autoOffsetForTopStatusWindow = false;
	if (resetLayout) {
		menuWasOffsetForTopStatusWindow = false;
		vrTopStatusWindowLayoutWasActive = false;
	}
	if (!willBeDocked) {
		const bool useVRTopStatusWindowLayout =
			REL::Module::IsVR() &&
			defaultWindowLayout.constrainedByTopStatusWindow;
		if (useVRTopStatusWindowLayout || (REL::Module::IsVR() && vrTopStatusWindowLayoutWasActive)) {
			if (useVRTopStatusWindowLayout && !vrTopStatusWindowLayoutWasActive) {
				preTopStatusWindowPos = windowPos;
				preTopStatusWindowSize = windowSizeForOverlap;
			}
			windowPos = useVRTopStatusWindowLayout ? defaultWindowPos : preTopStatusWindowPos;
			windowSizeForOverlap = useVRTopStatusWindowLayout ? defaultWindowSize : preTopStatusWindowSize;
			autoOffsetForTopStatusWindow = useVRTopStatusWindowLayout;
			restoreAfterTopStatusWindow = !useVRTopStatusWindowLayout && vrTopStatusWindowLayoutWasActive;
			vrTopStatusWindowLayoutWasActive = useVRTopStatusWindowLayout;
		} else if (!REL::Module::IsVR()) {
			// An explicit drag replaces the placement saved before automatic displacement.
			if (auto* movingWindow = ImGui::GetCurrentContext()->MovingWindow;
				movingWindow && movingWindow == ImGui::FindWindowByName(title.c_str())) {
				menuWasOffsetForTopStatusWindow = false;
			}
			// Test the saved position, not the already-displaced window, until it is clear.
			const ImVec2 originalWindowPos = menuWasOffsetForTopStatusWindow ? preTopStatusWindowPos : windowPos;
			windowPos = originalWindowPos;
			if (menuWasOffsetForTopStatusWindow)
				windowSizeForOverlap = preTopStatusWindowSize;
			autoOffsetForTopStatusWindow =
				OverlayRenderer::MoveWindowBelowShaderCompilationStatus(windowPos, windowSizeForOverlap, centeredPivot);
			if (autoOffsetForTopStatusWindow && !menuWasOffsetForTopStatusWindow) {
				preTopStatusWindowPos = originalWindowPos;
				preTopStatusWindowSize = windowSizeForOverlap;
				menuWasOffsetForTopStatusWindow = true;
			} else if (!autoOffsetForTopStatusWindow && menuWasOffsetForTopStatusWindow) {
				windowPos = preTopStatusWindowPos;
				restoreAfterTopStatusWindow = true;
				menuWasOffsetForTopStatusWindow = false;
			}
		}
		if (REL::Module::IsVR()) {
			menuWasOffsetForTopStatusWindow = false;
		}
	} else {
		menuWasOffsetForTopStatusWindow = false;
		vrTopStatusWindowLayoutWasActive = false;
	}

	const bool lockVRMenuToCanvas = VRMenuPositioningPolicy::ShouldLockDesktopCanvas(
		REL::Module::IsVR(),
		vrMenuLayoutUnlocked);
	const auto* viewport = ImGui::GetMainViewport();
	const float windowPadding = MenuUI::Layout::CanvasPadding;
	const ImVec2 maximumWindowSize{ std::max(1.0f, viewport->WorkSize.x - windowPadding * 2),
		std::max(1.0f, viewport->WorkSize.y - windowPadding * 2) };
	auto minimumWindowSize = MenuUI::Layout::MinimumSize(ImGui::GetFontSize(), maximumWindowSize, ImGui::GetStyle().WindowMinSize);
	// Compilation status can temporarily leave less than the normal usable height.
	if (defaultWindowLayout.constrainedByTopStatusWindow)
		minimumWindowSize.y = std::min(minimumWindowSize.y, defaultWindowSize.y);
	const bool unusableDockedWindow = willBeDocked &&
	                                  (windowSizeForOverlap.x < minimumWindowSize.x || windowSizeForOverlap.y < minimumWindowSize.y);
	if (resetMenuDocking || (resetLayout && REL::Module::IsVR()) || unusableDockedWindow) {
		windowPos = defaultWindowPos;
		windowSizeForOverlap = defaultWindowSize;
		willBeDocked = false;
		if (auto* existingWindow = ImGui::FindWindowByName(title.c_str());
			existingWindow && existingWindow->DockIsActive) {
			// A docked window must be detached before fixed canvas geometry can apply.
			ImGui::DockContextProcessUndockWindow(ImGui::GetCurrentContext(), existingWindow);
		}
	}
	bool repairWindowBounds = !willBeDocked &&
	                          ClampSettingsWindowToCanvas(windowPos, windowSizeForOverlap, defaultWindowLayout);
	static bool initialHeightApplied = false;
	const bool applyInitialHeight = !initialHeightApplied || resetLayout;
	const auto& nextWindow = ImGui::GetCurrentContext()->NextWindowData;
	const bool pendingDock = (nextWindow.HasFlags & ImGuiNextWindowDataFlags_HasDock) && nextWindow.DockId != 0;
	if (!willBeDocked && !pendingDock && (applyInitialHeight || (REL::Module::IsVR() && autoOffsetForTopStatusWindow))) {
		// Grow below the existing top edge so compilation status retains its space.
		const float bottom = viewport->WorkPos.y + viewport->WorkSize.y - windowPadding;
		MenuUI::Layout::FitHeightToBottom(windowPos, windowSizeForOverlap, bottom);
		if (applyInitialHeight && autoOffsetForTopStatusWindow) {
			auto restoreLayout = defaultWindowLayout;
			restoreLayout.constrainedByTopStatusWindow = false;
			ClampSettingsWindowToCanvas(preTopStatusWindowPos, preTopStatusWindowSize, restoreLayout);
			MenuUI::Layout::FitHeightToBottom(preTopStatusWindowPos, preTopStatusWindowSize, bottom);
		}
		repairWindowBounds = true;
		initialHeightApplied = true;
	}
	const bool headsetPointer = REL::Module::IsVR() && globals::features::vr.IsMenuPointerInHeadset();
	if (headsetPointer) {
		auto* context = ImGui::GetCurrentContext();
		auto* menuWindow = ImGui::FindWindowByName(title.c_str());
		if (context->MovingWindow && context->MovingWindow->RootWindow == menuWindow) {
			if (context->ActiveId == menuWindow->MoveId)
				ImGui::ClearActiveID();
			context->MovingWindow = nullptr;
		}
	}

	if (!willBeDocked) {
		const auto windowPosCond = (repairWindowBounds || unusableDockedWindow || autoOffsetForTopStatusWindow || restoreAfterTopStatusWindow) ? ImGuiCond_Always : layoutCond;
		ImGui::SetNextWindowPos(windowPos, windowPosCond, centeredPivot);
		const auto windowSizeCond = (repairWindowBounds || unusableDockedWindow || autoOffsetForTopStatusWindow || restoreAfterTopStatusWindow) ? ImGuiCond_Always : layoutCond;
		ImGui::SetNextWindowSize(windowSizeForOverlap, windowSizeCond);
		ImGui::SetNextWindowSizeConstraints(minimumWindowSize, maximumWindowSize);
	}
	resetLayout = false;
	resetMenuDocking = false;

	// Determine window flags based on docking state
	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	if (lockVRMenuToCanvas) {
		windowFlags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoDocking;
	}
	if (headsetPointer)
		windowFlags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoDocking;
	const bool steamVRUndockedWindow = useSteamVRWindowControls && !willBeDocked;

	// Only hide title bar when not docked
	if (!willBeDocked) {
		windowFlags |= ImGuiWindowFlags_NoTitleBar;
	}
	if (steamVRUndockedWindow || (useOpenCompositeStableHeader && !willBeDocked)) {
		// Headset menus use one custom resize handler for the corner.
		windowFlags |= ImGuiWindowFlags_NoResize;
	}

	bool keepOpen = IsEnabled;
	ImGui::SetNextWindowBgAlpha(MenuUI::SurfaceOpacity::Resolve(settings.Theme.SurfaceOpacity.Background, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).w));
	const bool contentsVisible = [&] {
		// A saved theme minimum must not override the viewport-bounded constraints.
		ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, minimumWindowSize);
		const SKSE::stl::scope_exit restoreMinimum([] { ImGui::PopStyleVar(); });
		return ImGui::Begin(title.c_str(), &keepOpen, windowFlags);
	}();
	if (contentsVisible) {
		ImGui::SetScrollX(0.0f);
		ImGui::SetScrollY(0.0f);

		// Update docking state tracking
		const bool actualDocked = ImGui::IsWindowDocked();
		const bool isDocked = actualDocked;
		wasDocked = actualDocked;
		const bool showSteamVRWindowControls = useSteamVRWindowControls && vrMenuLayoutUnlocked && !isDocked;

		const float uiScale = ImGui::GetStyle().FontScaleMain;
		// Header action glyphs do not depend on optional icon textures.
		const bool canShowIcons = settings.Theme.ShowActionIcons;

		// Render header using extracted component
		MenuHeaderRenderer::RenderHeader(
			isDocked,
			canShowIcons,
			uiScale,
			uiIcons,
			useOpenCompositeStableHeader,
			showSteamVRWindowControls,
			mainDockSpaceId);

		// Main content starts here - no additional separator needed as it's already handled in the conditions above

		float footer_height = settings.Theme.ShowFooter ?
		                          (ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 3) :
		                          0.0f;

		// Static storage for menu state - must persist across frames
		static size_t selectedMenu = 0;
		static std::map<std::string, bool> categoryExpansionStates;

		// Render feature list using extracted component
		FeatureListRenderer::RenderFeatureList(
			footer_height,
			selectedMenu,
			featureSearch,
			pendingFeatureSelection,
			categoryExpansionStates,
			[&]() { DrawGeneralSettings(); },
			[&]() { DrawAdvancedSettings(); });

		if (settings.Theme.ShowFooter) {
			ImGui::Spacing();
			ImGui::SeparatorEx(ImGuiSeparatorFlags_Horizontal, ThemeManager::Constants::SEPARATOR_THICKNESS);
			ImGui::Spacing();
			DrawFooter();
		}

		// Draw global popups (needs to be called once per frame)
		Util::DrawClearShaderCacheConfirmation();

		if (showSteamVRWindowControls) {
			MenuHeaderRenderer::RenderSteamVRResizeHandles(uiScale, minimumWindowSize);
		} else {
			MenuHeaderRenderer::RenderResizeGrip(uiScale, minimumWindowSize, useOpenCompositeStableHeader && vrMenuLayoutUnlocked && !isDocked);
		}
	}
	ImGui::End();

	const auto* imguiContext = ImGui::GetCurrentContext();
	if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
		ImGui::IsMouseReleased(ImGuiMouseButton_Right) ||
		(imguiContext &&
			(imguiContext->ActiveIdHasBeenEditedThisFrame ||
				imguiContext->NavActivateId != 0))) {
		RequestSettingsDirtyCheck();
	}
	UpdateSettingsDirtyState();

	if (!keepOpen)
		CloseMenu();
}

/** Draw interface preferences and startup controls using their existing settings owners. */
void Menu::DrawGeneralSettings()
{
	// Prepare settings state for the renderer
	SettingsTabRenderer::SettingsState state{
		.settingToggleKey = settingToggleKey,
		.settingsEffectsToggle = settingsEffectsToggle,
		.settingNeuralRenderingToggleKey = settingNeuralRenderingToggleKey,
		.settingOverlayToggleKey = settingOverlayToggleKey
	};

	// Render settings using extracted component
	SettingsTabRenderer::RenderGeneralSettings(state, [this]() { DrawDisableAtBootSettings(); });
}

/** Draw developer tools through their shared native controls. */
void Menu::DrawAdvancedSettings()
{
	// Render advanced settings using extracted component
	AdvancedSettingsRenderer::RenderAdvancedSettings();
}

void Menu::DrawDisableAtBootSettings()
{
	auto state = globals::state;
	auto& disabledFeatures = state->GetDisabledFeatures();

	ImGui::TextUnformatted("Startup changes require saving and restart");
	Util::AddTooltip(
		"Checked features load at startup. Unchecked features and their shaders will not load after you save settings and restart the game. "
		"Every later change here, including re-enabling a feature, requires saving and another restart.\n\n"
		"For in-game on/off switching, use the Enabled toggle in each feature's own settings.");

	ImGui::Spacing();

	auto featureList = Feature::GetFeatureList();
	std::sort(featureList.begin(), featureList.end(), [](Feature* a, Feature* b) {
		const int order = _stricmp(a->GetDisplayName().c_str(), b->GetDisplayName().c_str());
		return order != 0 ? order < 0 : a->GetShortName() < b->GetShortName();
	});

	for (auto* feature : featureList) {
		if (feature->IsHiddenFromUserView())
			continue;

		const std::string featureName = feature->GetShortName();
		const bool isReverseZ = feature == &globals::features::reverseZ;
		bool enabled = isReverseZ ? globals::features::reverseZ.IsEnabledAtStartup() : !state->IsFeatureDisabled(featureName);

		const auto label = feature->GetDisplayName() + "###" + featureName;
		if (Util::Widgets::Checkbox(label.c_str(), &enabled)) {
			if (isReverseZ)
				globals::features::reverseZ.SetEnabledAtStartup(enabled);
			else
				disabledFeatures[featureName] = !enabled;
		}
		MenuUI::SettingsSearch::NotifyControl(featureName.c_str());
	}
}

void Menu::DrawFooter()
{
	const double now = ImGui::GetTime();
	if (systemCommitLastRefreshTime < 0.0 || now < systemCommitLastRefreshTime || now - systemCommitLastRefreshTime >= 1.0) {
		const auto sample = Util::QuerySystemMemory();
		systemCommitSampleValid = sample.valid;
		systemCommitCurrentBytes = sample.commitUsedBytes;
		systemCommitTotalBytes = sample.commitLimitBytes;
		systemCommitLastRefreshTime = now;
	}

	const std::string items[]{
		std::format("Game Version: {} {}", magic_enum::enum_name(REL::Module::GetRuntime()), Util::GetFormattedVersion(REL::Module::get().version())),
		std::format("D3D12 Swap Chain: {}", globals::features::upscaling.d3d12SwapChainActive ? "Active" : "Inactive"),
		systemCommitSampleValid ? std::format("Commit: {:.1f} / {:.1f} GB", BytesToGiB(systemCommitCurrentBytes), BytesToGiB(systemCommitTotalBytes)) : "Commit: unavailable",
		std::format("GPU: {}", globals::state->adapterDescription)
	};
	const auto& style = ImGui::GetStyle();
	const float bulletWidth = ImGui::GetFontSize() + style.FramePadding.x * 2;
	float rowWidth = style.ItemSpacing.x * static_cast<float>(std::size(items) - 1);
	for (const auto& item : items)
		rowWidth += bulletWidth + ImGui::CalcTextSize(item.c_str(), nullptr, false).x;
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - rowWidth) * .5f));

	constexpr size_t commitIndex = 2;
	for (size_t index = 0; index < std::size(items); ++index) {
		if (index > 0)
			ImGui::SameLine();
		{
			const bool warn = index == commitIndex && systemCommitSampleValid && systemCommitTotalBytes < Util::RecommendedSystemCommitBytes;
			if (warn)
				ImGui::PushStyleColor(ImGuiCol_Text, Util::Colors::GetError());
			const SKSE::stl::scope_exit restoreColor([warn] { if (warn) ImGui::PopStyleColor(); });
			ImGui::BulletText("%s", items[index].c_str());
		}
		if (index == commitIndex) {
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::TextWrapped("Windows committed memory / total commit capacity. Recommended minimum total: 128 GB on all systems. Magenta indicates lower total capacity.");
		}
	}
}

void Menu::ApplyPendingLayoutReset()
{
	if (!ImGui::GetCurrentContext() || ImGui::GetCurrentContext()->WithinFrameScope ||
		!pendingLayoutReset.exchange(false))
		return;

	EnsureSettingsDirtyBaseline();
	const ThemeSettings defaults{};
	RequestThemeDirtyCheck();
	settings.GlobalScale = ThemeManager::Constants::DEFAULT_GLOBAL_SCALE;
	settings.Theme.FontSize = defaults.FontSize;
	settings.Theme.Style = defaults.Style;
	settings.UseResolutionFont = true;
	for (size_t role = 0; role < settings.Theme.FontRoles.size(); ++role)
		settings.Theme.FontRoles[role].SizeScale = defaults.FontRoles[role].SizeScale;
	pendingFontReload = true;
	featureSearch.clear();
	pendingFeatureSelection.clear();
	FeatureListRenderer::ResetLayout();
	if (REL::Module::IsVR())
		globals::features::vr.ResetMenuLayout();
	resetLayout = true;
	resetMenuDocking = true;

	settingToggleKey = settingSkipCompilationKey = settingsEffectsToggle = false;
	settingNeuralRenderingToggleKey = settingOverlayToggleKey = false;
	settingShaderBlockPrevKey = settingShaderBlockNextKey = false;
	settingCSEditorToggleKey = settingScreenshotKey = false;
	ImGui::ClearActiveID();
	ImGui::GetCurrentContext()->MovingWindow = nullptr;
	if (!ImGui::GetCurrentContext()->OpenPopupStack.empty())
		ImGui::ClosePopupToLevel(0, false);
	ImGui::GetIO().ClearInputKeys();
	if (auto* window = ImGui::FindWindowByName("###CommunityShaders")) {
		for (auto* child : ImGui::GetCurrentContext()->Windows) {
			if (child == window || child->RootWindow == window) {
				child->FontWindowScale = 1.0f;
				ImGui::SetScrollX(child, 0.0f);
				ImGui::SetScrollY(child, 0.0f);
			}
		}
	}
	OpenMenu(true);
	RequestSettingsDirtyCheck();
	logger::info("Menu layout, sidebar and typography reset");
}

/**
 * @brief Main overlay rendering coordinator
 *
 * Delegates all overlay rendering to OverlayRenderer while providing necessary
 * callbacks for input processing, settings rendering, and key mapping. This method
 * serves as the bridge between Menu's state and the extracted overlay rendering logic.
 *
 * Handles VR setup, input event processing, shader compilation status, feature overlays,
 * A/B testing, and ImGui frame management through the specialized renderer component.
 */
void Menu::DrawOverlay()
{
	ApplyPendingLayoutReset();
	// Only process reloads when ImGui is NOT in an active frame
	ImGuiContext* ctx = ImGui::GetCurrentContext();
	bool canReload = ctx && !ctx->WithinFrameScope && ctx->WithinEndChildID == 0;

	// Process deferred font reload BEFORE any ImGui operations
	// This is the safest place to do font atlas modifications
	if (pendingFontReload && canReload) {
		// Call ReloadFont first - only clear flag if it succeeds
		if (ThemeManager::ReloadFont(*this, cachedFontSize)) {
			// Reload completed successfully
			pendingFontReload = false;
		} else {
			// Reload failed - keep flag true to retry next frame
			logger::warn("Menu::DrawOverlay() - Font reload failed, will retry next frame");
		}
	}

	// Process deferred icon reload BEFORE rendering
	if (pendingIconReload && canReload) {
		if (Util::IconLoader::InitializeMenuIcons(this)) {
			pendingIconReload = false;
		} else {
			logger::warn("Menu::DrawOverlay() - Icon reload failed, will retry next frame");
		}
	}

	OverlayRenderer::RenderOverlay(
		*this,
		[this]() {
			ProcessInputEventQueue();
			UpdateIdleCameraSuppression();
		},
		[this]() { DrawSettings(); },
		[](std::vector<InputCombo> keys) -> const char* {
			static std::string result_cache;
			result_cache = Util::Input::KeyIdToString(keys);
			return result_cache.c_str();
		},
		cachedFontSize,
		ThemeManager::ResolveFontSize(*this));
}

bool Menu::IsMenuSessionOpen() const
{
	const auto* editorWindow = EditorWindow::GetSingleton();
	return StartupMemoryWarning::IsBlocking() || IsEnabled || (editorWindow && editorWindow->open);
}

void Menu::UpdateIdleCameraSuppression()
{
	if (ShouldSwallowInput())
		vanityCameraSuppression.Request();
	else
		vanityCameraSuppression.Release();
}

bool Menu::HasClosedMenuOverlay() const
{
	return PerformanceTuningRenderer::HasClosedMenuMeasurement() ||
	       globals::features::upscaling.GetVRLoadingStatus().IsVisible();
}

bool Menu::SetUIPreferences(const json& a_patch)
{
	std::string error;
	try {
		if (!UIPreferences::Valid(a_patch)) {
			error = "The UI preference patch contains unsupported fields or values.";
		} else if (Util::IsSettingsSaveBlocked(globals::state) ||
				   PerformanceTuningRenderer::BlocksSettingsInteraction() || ABTestingManager::GetSingleton()->IsEnabled()) {
			error = "UI preferences cannot be changed while settings are owned by another operation.";
		} else if (a_patch.contains("Performance Overlay") && !globals::features::performanceOverlay.loaded) {
			error = "Performance Overlay is unavailable.";
		} else {
			const auto preference = [this](const std::string& section, const std::string& key) -> bool& {
				if (section == "Performance Overlay")
					return globals::features::performanceOverlay.settings.ShowInOverlay;
				return key == "SkipConstraintWarning" ? settings.SkipConstraintWarning : settings.SkipClearCacheConfirmation;
			};
			auto pending = pendingUIPreferences;
			bool changed = false;
			for (const auto& [section, values] : a_patch.items()) {
				for (const auto& [key, value] : values.items()) {
					if (preference(section, key) != value.get<bool>()) {
						pending[section][key] = value;
						changed = true;
					}
				}
			}
			for (const auto& [section, values] : a_patch.items()) {
				for (const auto& [key, value] : values.items())
					preference(section, key) = value.get<bool>();
			}
			pendingUIPreferences.swap(pending);
			if (changed)
				RequestSettingsDirtyCheck();
			return IsMenuSessionOpen() || SaveUIPreferences();
		}
	} catch (const std::exception& exception) {
		error = exception.what();
	} catch (...) {
		error = "An unknown error prevented changing UI preferences.";
	}
	ReportSettingsSaveResult(false, error);
	return false;
}

bool Menu::SaveUIPreferences()
{
	if (pendingUIPreferences.empty())
		return true;
	std::string error;
	try {
		if (ABTestingManager::GetSingleton()->IsEnabled()) {
			error = "UI preferences cannot be saved during A/B testing.";
		} else if (!globals::state) {
			error = "Settings are unavailable.";
		} else if (Util::IsSettingsSaveBlocked(globals::state) || PerformanceTuningRenderer::BlocksSettingsInteraction()) {
			error = "UI preferences cannot be saved while settings are owned by another operation.";
		} else {
			// A later bulk preset/default edit supersedes an earlier explicit UI edit.
			const json current{ { "Menu", { { "SkipConstraintWarning", settings.SkipConstraintWarning },
											  { "SkipClearCacheConfirmation", settings.SkipClearCacheConfirmation } } },
				{ "Performance Overlay", { { "ShowInOverlay", globals::features::performanceOverlay.settings.ShowInOverlay } } } };
			json patch = pendingUIPreferences;
			for (auto owner = patch.begin(); owner != patch.end();) {
				for (auto value = owner->begin(); value != owner->end();)
					if (*value != current.at(owner.key()).at(value.key()))
						value = owner->erase(value);
					else
						++value;
				if (owner->empty())
					owner = patch.erase(owner);
				else
					++owner;
			}
			if (patch.empty()) {
				pendingUIPreferences.clear();
				RequestSettingsDirtyCheck();
				return true;
			}
			// Prepare only affected baseline sections; the commit below cannot allocate.
			json baselineUpdates = json::object();
			if (settingsDirtyBaselineInitialized) {
				for (const auto& [section, values] : patch.items()) {
					const auto saved = settingsDirtyBaseline.find(section);
					if (saved != settingsDirtyBaseline.end() && saved->is_object()) {
						baselineUpdates[section] = *saved;
						baselineUpdates[section].update(values);
					}
				}
			}
			if (globals::state->SaveUIPreferences(patch, error)) {
				for (auto& [section, values] : baselineUpdates.items())
					settingsDirtyBaseline.at(section).swap(values);
				pendingUIPreferences.clear();
				ReportSettingsSaveResult(true, "UI preferences saved.");
				return true;
			}
		}
	} catch (const std::exception& exception) {
		error = exception.what();
	} catch (...) {
		error = "An unknown error prevented saving UI preferences.";
	}
	logger::warn("UI preferences were not saved: {}", error);
	ReportSettingsSaveResult(false, "UI preferences were not saved: " + error + " Reopen and close the menu to retry.");
	return false;
}

void Menu::OpenMenu(bool a_cancelUserMeasurement)
{
	if (StartupMemoryWarning::IsBlocking())
		return;
	if (a_cancelUserMeasurement)
		PerformanceTuningRenderer::CancelUserMeasurements();
	if (IsEnabled || PerformanceTuningRenderer::HasExclusiveMeasurement())
		return;

	IsEnabled = true;
	RequestThemeDirtyCheck();
	MenuUI::SettingsSearch::Invalidate();
#ifdef DEVBENCH_BRIDGE_ENABLED
	MenuUI::DevBenchViewport::Invalidate();
#endif
	if (globals::features::vr.IsOpenVRCompatible()) {
		auto& vr = globals::features::vr;
		vr.ResetMenuInputRuntimeState();
		vr.RequestFixedWorldMenuReanchor();
	}
}

void Menu::CloseMenu()
{
	if (StartupMemoryWarning::IsBlocking())
		return;
	ClearHotkeyBindingError();
	auto* editorWindow = EditorWindow::GetSingleton();
	const bool editorWasOpen = editorWindow && editorWindow->open;
	if (!IsEnabled && !editorWasOpen)
		return;

	if (editorWindow) {
		editorWindow->open = false;
		editorWindow->UpdateOpenState();
	}
	if (IsEnabled) {
		IsEnabled = false;
		SaveUIPreferences();
	}
	MenuUI::SettingsSearch::CancelReveal();
	globals::features::upscaling.EndFoveatedMaskVisualization();
#ifdef DEVBENCH_BRIDGE_ENABLED
	MenuUI::DevBenchViewport::Invalidate();
#endif
	systemCommitLastRefreshTime = -1.0;

	PerformanceTuningRenderer::NotifyMenuClosed();

	if (globals::features::vr.IsOpenVRCompatible())
		globals::features::vr.ResetMenuInputRuntimeState();
}

const char* Menu::GetHotkeyBindingError(const std::vector<InputCombo>& a_binding) const
{
	if (rejectedHotkeyBinding == &a_binding)
		return "Shortcut unchanged: F12 is reserved for RenderDoc, even when disabled. Choose another key or add Ctrl, Shift or Alt.";
	if (!RenderDocShortcut::Conflicts(a_binding))
		return nullptr;
	if (&a_binding == &settings.ScreenshotKey)
		return "Saved F12 screenshot shortcut is inactive: F12 is reserved for RenderDoc. Choose Print Screen or another shortcut.";
	if (&a_binding == &settings.ToggleKey)
		return "Saved F12 menu shortcut is inactive: F12 is reserved for RenderDoc. Ctrl+Shift+End resets and reopens CSX so you can choose another shortcut.";
	return "Saved F12 shortcut is inactive: F12 is reserved for RenderDoc. Choose another key or add Ctrl, Shift or Alt.";
}

bool Menu::HasReservedHotkeyBindings() const
{
	const std::vector<InputCombo>* bindings[] = {
		&settings.ToggleKey, &settings.SkipCompilationKey, &settings.EffectToggleKey,
		&settings.NeuralRenderingToggleKey, &settings.OverlayToggleKey,
		&settings.ShaderBlockPrevKey, &settings.ShaderBlockNextKey,
		&settings.CSEditorToggleKey, &settings.ScreenshotKey
	};
	return std::ranges::any_of(bindings, [](const auto* binding) { return RenderDocShortcut::Conflicts(*binding); });
}

bool Menu::TryAssignHotkey(std::vector<InputCombo>& a_binding, std::vector<InputCombo> a_proposed)
{
	if (RenderDocShortcut::Conflicts(a_proposed)) {
		rejectedHotkeyBinding = &a_binding;
		return false;
	}
	a_binding = std::move(a_proposed);
	ClearHotkeyBindingError();
	return true;
}

/**
 * @brief Processes queued input events for both VR and non-VR devices
 *
 * This method handles the complex logic of routing input events to appropriate handlers:
 * - VR controller events are forwarded to the VR system for specialized processing
 * - Non-VR events (keyboard, mouse) are processed directly for ImGui integration
 * - Includes key state normalization and stuck key detection/correction
 *
 * The method maintains thread safety through mutex protection of the input event queue.
 *
 * @note This method contains Menu-specific logic and state management that makes it
 *       inappropriate for extraction to a utility class.
 */
static std::vector<InputCombo> DeriveCSEditorKey(const std::vector<InputCombo>& menuKey)
{
	bool hasShift = false;
	uint32_t baseKey = 0;

	for (const auto& combo : menuKey) {
		uint32_t vk = combo.GetKey();
		if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) {
			hasShift = true;
		} else if (vk != VK_CONTROL && vk != VK_LCONTROL && vk != VK_RCONTROL &&
				   vk != VK_MENU && vk != VK_LMENU && vk != VK_RMENU) {
			baseKey = vk;
		}
	}

	if (hasShift || baseKey == 0)
		return {};

	return { InputCombo::Keyboard(VK_SHIFT), InputCombo::Keyboard(baseKey) };
}

static void ForwardKeyboardInput(uint32_t a_key, bool a_pressed)
{
	// DirectInput loses key-up events after alt-tab; validate against OS state.
	const bool pressed = a_pressed && (GetAsyncKeyState(a_key) & Menu::Constants::KEY_PRESSED_MASK);
	auto& io = ImGui::GetIO();
	io.AddKeyEvent(Util::Input::VirtualKeyToImGuiKey(a_key), pressed);
	if (a_key == VK_LCONTROL || a_key == VK_RCONTROL)
		io.AddKeyEvent(ImGuiMod_Ctrl, pressed);
	else if (a_key == VK_LSHIFT || a_key == VK_RSHIFT)
		io.AddKeyEvent(ImGuiMod_Shift, pressed);
	else if (a_key == VK_LMENU || a_key == VK_RMENU)
		io.AddKeyEvent(ImGuiMod_Alt, pressed);
}

bool Menu::ConsumeNestedEscape(bool a_down, bool a_up)
{
	const auto& context = *ImGui::GetCurrentContext();
	const bool nested = context.ActiveId != 0 || context.IO.WantTextInput ||
	                    ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	if (a_down)
		escapeConsumed = nested;
	const bool consumed = escapeConsumed || nested;
	if (a_up)
		escapeConsumed = false;
	return consumed;
}

void Menu::ProcessInputEventQueue()
{
	std::vector<KeyEvent> queuedEvents;
	{
		std::unique_lock<std::shared_mutex> mutex(_inputEventMutex);
		queuedEvents.swap(_keyEventQueue);
	}
	// Runtime and hotkey callbacks may enqueue input; dispatch only our owned batch.
	ImGuiIO& io = ImGui::GetIO();
	// Split the queue into VR and non-VR events
	std::vector<KeyEvent> vrEvents;
	std::vector<KeyEvent> nonVREvents;
	for (auto& event : queuedEvents) {
		bool isVRController = ((event.device == RE::INPUT_DEVICE::kVivePrimary || event.device == RE::INPUT_DEVICE::kViveSecondary ||
								event.device == RE::INPUT_DEVICE::kOculusPrimary || event.device == RE::INPUT_DEVICE::kOculusSecondary ||
								event.device == RE::INPUT_DEVICE::kWMRPrimary || event.device == RE::INPUT_DEVICE::kWMRSecondary));

		if (globals::features::vr.IsOpenVRCompatible() && isVRController) {
			vrEvents.push_back(event);
		} else {
			nonVREvents.push_back(event);
		}
	}
	// Process VR events in VR
	if (!vrEvents.empty()) {
		globals::features::vr.ProcessVREvents(vrEvents);
	}

	// Process non-VR events in Menu
	for (auto& event : nonVREvents) {
		if (event.eventType == RE::INPUT_EVENT_TYPE::kChar) {
			io.AddInputCharacter(event.keyCode);
			continue;
		}
		if (event.device == RE::INPUT_DEVICE::kMouse) {
			logger::trace("Detect mouse scan code {} value {} pressed: {}", event.keyCode, event.value, event.IsPressed());
			auto* ew = EditorWindow::GetSingleton();
			bool flying = ew && ew->IsPreviewFlying();
			if (event.keyCode > 7) {  // middle scroll
				if (ew && ew->previewMode == EditorWindow::PreviewMode::FreeCamera) {
					ew->AdjustFlySpeed(event.keyCode == 8 ? 1.0f : -1.0f);
				}
			} else if (!flying && event.keyCode < ImGuiMouseButton_COUNT) {
				io.AddMouseButtonEvent(event.keyCode, event.IsPressed());
			}
		}

		if (event.device == RE::INPUT_DEVICE::kKeyboard) {
			uint32_t key = Util::Input::DIKToVK(event.keyCode);
			logger::trace("Detected key code {} ({})", event.keyCode, key);
			if (key == event.keyCode)
				key = MapVirtualKeyEx(event.keyCode, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout(0));
			// A fresh press ends ownership of an earlier release lost during a focus change.
			if (event.IsDown())
				_comboFiredKeys.erase(key);
			if (StartupMemoryWarning::IsBlocking()) {
				// A key owned by this dialog must not fire a hotkey on release after Continue.
				if (event.IsPressed())
					_comboFiredKeys.insert(key);
				else
					_comboFiredKeys.erase(key);
				ForwardKeyboardInput(key, key != VK_ESCAPE && event.IsPressed());
				continue;
			}

			static const std::vector<InputCombo> resetShortcut{
				InputCombo::Keyboard(VK_CONTROL), InputCombo::Keyboard(VK_SHIFT), InputCombo::Keyboard(VK_END)
			};
			if (key == VK_END && (layoutResetKeyHeld || (event.IsDown() && InputCombo::MatchesKeyboardCombo(resetShortcut, key)))) {
				if (event.IsDown() && !layoutResetKeyHeld)
					RequestLayoutReset();
				layoutResetKeyHeld = event.IsPressed();
				if (!layoutResetKeyHeld)
					_comboFiredKeys.erase(key);
				continue;
			}

			const bool wasCapturingHotkey = IsCapturingHotkeyInput();

			if (event.IsDown() && !wasCapturingHotkey && HomePageRenderer::TryCompleteFirstTimeSetupFromInput(key, wasCapturingHotkey)) {
				escapeConsumed = key == VK_ESCAPE;
				continue;
			}

			const bool nestedEscape = key == VK_ESCAPE && ConsumeNestedEscape(event.IsDown(), event.IsUp());

			auto shaderCache = globals::shaderCache;
			const bool screenshotHotkeyActive =
				globals::features::screenshotFeature.IsRuntimeEnabled();
			auto dispatchHotkeyActions = [this, key, shaderCache, screenshotHotkeyActive](bool combosOnly) {
				struct KeyAction
				{
					std::vector<InputCombo>& settingKey;
					std::function<void()> action;
					bool active = true;
					bool (*matches)(const std::vector<InputCombo>&, uint32_t) = RenderDocShortcut::MatchesAssignableBinding;
				};

				KeyAction keyActions[] = {
					{ settings.ToggleKey, [this, key, combosOnly]() {
						 if (!HomePageRenderer::ShouldShowFirstTimeSetup()) {
							 if (IsMenuSessionOpen()) {
								 CloseMenu();
							 } else {
								 OpenMenu(true);
								 ImGui::GetIO().ClearInputKeys();  // Prevent toggle key from remaining "held" in ImGui after open.
							 }
						 } else {
							 HomePageRenderer::TryCompleteFirstTimeSetup(key, IsCapturingHotkeyInput(), combosOnly);
						 }
					 } },
					{ settings.SkipCompilationKey, [this, shaderCache]() { if (!ShouldSwallowInput() && shaderCache->IsCompiling()) shaderCache->SetBackgroundCompilation(true); } },
					{ settings.EffectToggleKey, [shaderCache]() { shaderCache->SetEnabled(!shaderCache->IsEnableRequested()); } },
					{ settings.NeuralRenderingToggleKey, []() { (void)globals::features::upscaling.ToggleNeuralRendering(); } },
					{ settings.ShaderBlockPrevKey, [this, shaderCache]() { if (settings.EnableShaderBlocking) shaderCache->IterateShaderBlock(); } },
					{ settings.ShaderBlockNextKey, [this, shaderCache]() { if (settings.EnableShaderBlocking) shaderCache->IterateShaderBlock(false); } },
					{ settings.OverlayToggleKey, []() { Menu::GetSingleton()->overlayVisible = !Menu::GetSingleton()->overlayVisible; } },
					{ settings.CSEditorToggleKey, []() {
						 if (PerformanceTuningRenderer::HasExclusiveMeasurement())
							 return;
						 auto* ew = EditorWindow::GetSingleton();
						 if (!ew)
							 return;
						 if (ew->GetPreviewMode() == EditorWindow::PreviewMode::FreeCamera) {
							 // Flying -> lock camera position for editing
							 ew->ToggleFreeCameraLock();
						 } else if (ew->IsInPreviewMode()) {
							 // Locked or PlayMode -> fully exit preview
							 ew->ExitPreviewMode();
						 } else {
							 CSEditor::ToggleEditorWindow();
						 }
					 } },
					{ settings.ScreenshotKey, []() { globals::features::screenshotFeature.RequestUiCapture(); }, screenshotHotkeyActive, ScreenshotShortcut::Matches },
				};

				// RenderDoc's capture key is a single, unmodified key; only consider it on key-up.
				if (!combosOnly && globals::features::renderDoc.HandleCaptureHotkey(key))
					return true;

				for (const auto& ka : keyActions) {
					const bool isCombo = ka.settingKey.size() > 1;
					if (ka.active &&
						isCombo == combosOnly &&
						ka.matches(ka.settingKey, key)) {
						ka.action();
						return true;
					}
				}

				return false;
			};

			if (!event.IsPressed()) {
				const bool comboFired = _comboFiredKeys.erase(key) != 0;
				// Skip key release if it was used to close the first-time setup dialog
				if (HomePageRenderer::ShouldSkipKeyRelease(key)) {
					io.AddKeyEvent(Util::Input::VirtualKeyToImGuiKey(key), event.IsPressed());
					continue;
				}

				struct HotkeyAction
				{
					std::vector<InputCombo>* settingKey;
					bool* settingFlag;
					std::function<void()> afterAssignment;
				};
				HotkeyAction hotkeyActions[] = {
					{ &settings.ToggleKey, &settingToggleKey, [this]() {
						 if (!settings.FirstTimeSetupCompleted)
							 settings.CSEditorToggleKey = DeriveCSEditorKey(settings.ToggleKey);
					 } },
					{ &settings.SkipCompilationKey, &settingSkipCompilationKey, {} },
					{ &settings.EffectToggleKey, &settingsEffectsToggle, {} },
					{ &settings.NeuralRenderingToggleKey, &settingNeuralRenderingToggleKey, {} },
					{ &settings.OverlayToggleKey, &settingOverlayToggleKey, {} },
					{ &settings.ShaderBlockPrevKey, &settingShaderBlockPrevKey, {} },
					{ &settings.ShaderBlockNextKey, &settingShaderBlockNextKey, {} },
					{ &settings.CSEditorToggleKey, &settingCSEditorToggleKey, {} },
					{ &settings.ScreenshotKey, &settingScreenshotKey, {} },
				};
				bool handled = false;
				for (auto& h : hotkeyActions) {
					if (*(h.settingFlag)) {
						// Cancelling capture preserves the binding and keeps setup open.
						if (HomePageRenderer::ShouldShowFirstTimeSetup() && (key == VK_RETURN || key == VK_ESCAPE)) {
							*(h.settingFlag) = false;  // Cancel hotkey capture mode
							handled = true;
							break;
						}

						// Ignore modifier-only key releases during recording
						bool isModifier = (key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL ||
										   key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT ||
										   key == VK_MENU || key == VK_LMENU || key == VK_RMENU);

						if (isModifier) {
							handled = true;
							break;
						}

						// Capture modifiers + key
						std::vector<InputCombo> combo;

						// Add active modifiers to combo
						if ((GetAsyncKeyState(VK_CONTROL) & Constants::KEY_PRESSED_MASK) &&
							key != VK_CONTROL && key != VK_LCONTROL && key != VK_RCONTROL)
							combo.push_back(InputCombo::Keyboard(VK_CONTROL));
						if ((GetAsyncKeyState(VK_SHIFT) & Constants::KEY_PRESSED_MASK) &&
							key != VK_SHIFT && key != VK_LSHIFT && key != VK_RSHIFT)
							combo.push_back(InputCombo::Keyboard(VK_SHIFT));
						if ((GetAsyncKeyState(VK_MENU) & Constants::KEY_PRESSED_MASK) &&
							key != VK_MENU && key != VK_LMENU && key != VK_RMENU)
							combo.push_back(InputCombo::Keyboard(VK_MENU));

						combo.push_back(InputCombo::Keyboard(key));

						if (TryAssignHotkey(*h.settingKey, std::move(combo))) {
							if (h.afterAssignment)
								h.afterAssignment();
							RequestSettingsDirtyCheck();
						}
						*(h.settingFlag) = false;
						handled = true;
						break;
					}
				}
				if (!handled && !nestedEscape) {
					// Single-key hotkeys fire on key-up; combos already fired on key-down.
					// If this key's key-down already fired a combo, suppress the single-key
					// binding so releasing the modifier first does not trigger it as well.
					if (!comboFired)
						dispatchHotkeyActions(false);
				}

				// Handle ESC key for menu and editor window
				auto* editorWindow = EditorWindow::GetSingleton();
				if (key == VK_ESCAPE && !handled && !nestedEscape) {
					if (editorWindow && editorWindow->IsInPreviewMode()) {
						editorWindow->ExitPreviewMode();
					} else if (editorWindow && editorWindow->open && editorWindow->ShouldHandleEscapeKey()) {
						editorWindow->open = false;
					} else if (IsEnabled && (!editorWindow || !editorWindow->open)) {
						CloseMenu();
					}
				}
			} else if (event.IsDown() && !wasCapturingHotkey && !nestedEscape) {
				// Fire combo hotkeys on the key-down transition so they respond on
				// press rather than release. IsDown() (not IsPressed()) ensures we
				// trigger only once instead of every frame the key is held.
				if (dispatchHotkeyActions(true) ||
					(RenderDocShortcut::IsCaptureKey(key) && !RenderDocShortcut::MatchesCaptureKey(key)))
					_comboFiredKeys.insert(key);
			}

			// Don't forward hotkey events to ImGui when input is captured (prevents e.g. End key scrolling the feature list)
			// SkipCompilationKey (ESC) is excluded - ESC must reach ImGui for menu/dialog close.
			const std::vector<InputCombo>* hotkeys[] = {
				&settings.ToggleKey, &settings.EffectToggleKey, &settings.NeuralRenderingToggleKey,
				&settings.OverlayToggleKey, &settings.ShaderBlockPrevKey, &settings.ShaderBlockNextKey,
				&settings.CSEditorToggleKey
			};
			const bool isHotkey = ShouldSwallowInput() &&
			                      ((screenshotHotkeyActive &&
									   ScreenshotShortcut::Matches(settings.ScreenshotKey, key)) ||
									  std::any_of(std::begin(hotkeys), std::end(hotkeys),
										  [key](const auto* combo) { return InputCombo::MatchesKeyboardCombo(*combo, key); }));

			// Key-up must clear ImGui state even when capture suppresses key-down.
			const bool isKeyDown = event.IsPressed();
			const bool suppressForwarding = isKeyDown && ((isHotkey && !nestedEscape) || wasCapturingHotkey);
			if (!suppressForwarding)
				ForwardKeyboardInput(key, isKeyDown);
		}
	}

	const auto directInputWheelRaw = _directInputWheelDelta.exchange(0, std::memory_order_relaxed);
	const float wheelY = static_cast<float>(directInputWheelRaw) / static_cast<float>(WHEEL_DELTA);
	if (wheelY != 0.0f)
		io.AddMouseWheelEvent(0.0f, wheelY);
}

void Menu::RecordDirectInputWheelDelta(std::int32_t a_delta)
{
	if (a_delta != 0)
		_directInputWheelDelta.fetch_add(a_delta, std::memory_order_relaxed);
}

bool Menu::IsCapturingHotkeyInput() const
{
	return settingToggleKey || settingSkipCompilationKey || settingsEffectsToggle || settingNeuralRenderingToggleKey ||
	       settingOverlayToggleKey || settingShaderBlockPrevKey || settingShaderBlockNextKey || settingCSEditorToggleKey || settingScreenshotKey;
}

void Menu::addToEventQueue(KeyEvent e)
{
	std::unique_lock<std::shared_mutex> mutex(_inputEventMutex);
	_keyEventQueue.emplace_back(e);
}

void Menu::OnFocusChanged()
{
	if (layoutResetKeyHeld)
		_comboFiredKeys.insert(VK_END);
	layoutResetKeyHeld = false;
	// Solves the alt+tab stuck issue, but disables tab after tabbing back in.
	if (const auto& inputMgr = RE::BSInputDeviceManager::GetSingleton()) {
		if (const auto& device = inputMgr->GetKeyboard()) {
			device->ClearInputState();
		}
	}
	// Allows tab to work again after alt+tabbing back in.
	ImGui::GetIO().ClearInputKeys();
}

void Menu::ProcessInputEvents(RE::InputEvent* const* a_events)
{
	for (auto it = *a_events; it; it = it->next) {
		// Accept button, char, and thumbstick events
		if (it->GetEventType() != RE::INPUT_EVENT_TYPE::kButton &&
			it->GetEventType() != RE::INPUT_EVENT_TYPE::kChar &&

			it->GetEventType() != RE::INPUT_EVENT_TYPE::kThumbstick

			)  // we do not care about non button/char/thumbstick events
			continue;

		if (it->GetEventType() == RE::INPUT_EVENT_TYPE::kButton) {
			addToEventQueue(KeyEvent(static_cast<RE::ButtonEvent*>(it)));
		} else if (it->GetEventType() == RE::INPUT_EVENT_TYPE::kChar) {
			addToEventQueue(KeyEvent(static_cast<CharEvent*>(it)));

		} else if (it->GetEventType() == RE::INPUT_EVENT_TYPE::kThumbstick) {
			addToEventQueue(KeyEvent(static_cast<RE::ThumbstickEvent*>(it)));
		}
	}
}

bool Menu::ShouldSwallowInput()
{
	return IsMenuSessionOpen() || HomePageRenderer::ShouldShowFirstTimeSetup();
}

bool Menu::ShouldBlockAllGameInput()
{
	return StartupMemoryWarning::IsBlocking() || HomePageRenderer::ShouldShowFirstTimeSetup();
}

bool Menu::IsPreviewFlying()
{
	auto editorWindow = EditorWindow::GetSingleton();
	return editorWindow && editorWindow->IsPreviewFlying();
}

void Menu::SelectFeatureMenu(const std::string& featureName)
{
	pendingFeatureSelection = featureName;
#ifdef DEVBENCH_BRIDGE_ENABLED
	MenuUI::DevBenchViewport::Invalidate();
#endif
	logger::info("Queued navigation to {} feature menu", featureName);
}
