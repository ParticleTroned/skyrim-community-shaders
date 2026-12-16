
#pragma once

#include "Feature.h"
#include "Menu/SurfaceOpacity.h"
#include "Menu/ThemeManager.h"
#include "Menu/ThemePalette.h"
#include "Utils/Input.h"
#include "Utils/Serialize.h"
#include "Utils/VanityCamera.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <dxgi1_4.h>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <winrt/base.h>

using json = nlohmann::json;

struct ImFont;

class Menu
{
public:
	/**
	 * @brief Semantic font roles for hierarchical UI typography
	 *
	 * FONT ROLE SYSTEM:
	 * =================
	 * Replaces legacy single-font approach with semantic typography system.
	 * Each role can use different font family, style, and size scaling.
	 *
	 * Roles:
	 * - Body (0):       Default UI text, setting labels, general content
	 * - Heading (1):    Feature section headers
	 * - Subheading (2): Subsection headers within features
	 * - Subtitle (3):   Secondary descriptive text, tooltips
	 *
	 * Theme JSON Configuration:
	 * "FontRoles": [
	 *   { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
	 *   { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
	 *   { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
	 *   { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 }
	 * ]
	 *
	 * SizeScale multiplies the base FontSize for each role.
	 * Example: FontSize=27, Heading SizeScale=1.05 â†’ 28.35px rendered size
	 *
	 * Migration from Legacy:
	 * Old "FontName" field auto-populates Body role on theme load.
	 * Themes without FontRoles get defaults (Jost family).
	 */
	enum class FontRole : std::uint8_t
	{
		Body = 0,    // Default UI text
		Title,       // Large title text (e.g., "CSX" header)
		Heading,     // Section headers (tabs, category labels)
		Subheading,  // Subsection headers (feature names, separators)
		Subtext,     // Smaller secondary text (descriptions, about content)
		Count        // Total number of roles
	};

	struct FontRoleDescriptor
	{
		std::string_view key;
		std::string_view displayName;
		float defaultScale;
	};

	static inline constexpr std::array<FontRoleDescriptor, static_cast<size_t>(FontRole::Count)> FontRoleDescriptors = {
		FontRoleDescriptor{ "Body", "Body Text", 1.0f },
		FontRoleDescriptor{ "Title", "Title", 1.0f },
		FontRoleDescriptor{ "Heading", "Headings", 1.0f },
		FontRoleDescriptor{ "Subheading", "Subheadings", 1.0f },
		FontRoleDescriptor{ "Subtext", "Subtext", 0.9f }
	};

	static constexpr std::string_view GetFontRoleKey(FontRole role)
	{
		return FontRoleDescriptors[static_cast<size_t>(role)].key;
	}

	static constexpr std::string_view GetFontRoleDisplayName(FontRole role)
	{
		return FontRoleDescriptors[static_cast<size_t>(role)].displayName;
	}

	static constexpr float GetFontRoleDefaultScale(FontRole role)
	{
		return FontRoleDescriptors[static_cast<size_t>(role)].defaultScale;
	}

	static std::optional<FontRole> ResolveFontRole(std::string_view key);

	~Menu();
	Menu(const Menu&) = delete;
	Menu& operator=(const Menu&) = delete;

	static Menu* GetSingleton()
	{
		static Menu menu;
		return &menu;
	}

	bool initialized = false;
	bool IsEnabled = false;
	double systemCommitLastRefreshTime = -1.0;
	std::uint64_t systemCommitCurrentBytes = 0;
	std::uint64_t systemCommitTotalBytes = 0;
	bool systemCommitSampleValid = false;

	/** Loads preferences, optionally preserving the active theme and its unsaved edits. */
	void Load(json& o_json, bool loadTheme = true);
	void Save(json& o_json);

	/** Loads a validated theme and its saved baseline; returns false without changing them on failure. */
	bool LoadTheme(json& o_json);
	void SaveTheme(json& o_json);
	/** Captures the active theme for portable exports without saving or normalizing it. */
	json ExportTheme() const { return CaptureThemeSnapshot(); }
	/** Captures menu preferences and unsaved theme state for a transactional import. */
	std::function<void()> CaptureInterfaceRollback();

	// Multi-theme support
	std::vector<std::string> DiscoverThemes();
	bool LoadThemePreset(const std::string& themeName);
	void CreateDefaultThemes();

	void Init();
	void DrawSettings();
	bool HasUnsavedSettings() const { return settingsDirty; }
	/** Returns cached theme dirtiness after processing pending invalidation. */
	bool HasUnsavedTheme() const;
	/** Invalidates theme dirtiness after a change outside the theme controls. */
	void RequestThemeDirtyCheck() { themeDirtyCheckRequested = true; }
	/** Accepts a successfully loaded or written theme as the edit baseline. */
	void AcceptCurrentThemeAsSaved();
	/** Whether a feature differs from the last successfully saved settings. */
	bool HasUnsavedFeatureSettings(const std::string& name) const { return dirtySettingsSections.contains(name); }
	void RequestSettingsDirtyCheck() { settingsDirtyCheckRequested = true; }
	/** Establishes a clean baseline before a bulk change, including before the first menu frame. */
	bool PrepareSettingsMutation() { return EnsureSettingsDirtyBaseline(); }
	void ResetSettingsDirtyState();
	void AcceptCurrentFeatureSettingsAsClean(const std::string& a_featureSettingsName);
	/** Accepts persisted format metadata while retaining unrelated unsaved feature values. */
	void AcceptSavedProfileMetadata(const nlohmann::json& a_settings);
	/** Persists setup before completing it, preserving unrelated edits and their saved baseline. */
	bool SaveFirstTimeSetup();
	/** Copies saved feature values and owned Menu fields in their root-settings shape. */
	bool CopySavedFeatureSettings(const std::string& a_name, json& a_settings);
	/** Capture feature-owned shortcuts while retaining their existing Menu storage. */
	void CaptureFeatureMenuSettings(const std::string& a_name, json& a_settings) const;
	/** Load captured shortcuts, or use their defaults when no snapshot is supplied. */
	void ApplyFeatureMenuSettings(const std::string& a_name, const json* a_settings);
	void ReportSettingsSaveResult(bool a_success, std::string a_message);
	void ClearSettingsSaveResult();
	const std::string& GetSettingsSaveMessage() const { return settingsSaveMessage; }
	bool IsSettingsSaveMessageError() const { return settingsSaveMessageIsError; }

	// Search bar state
	std::string featureSearch;  // For left pane feature search
	void DrawOverlay();
	/// True while either the main menu or its CSX Editor surface is open.
	bool IsMenuSessionOpen() const;
	/// True when a status-only overlay must remain visible with the menu closed.
	bool HasClosedMenuOverlay() const;
	/// Opens a fresh main-menu session and prepares VR positioning/input state.
	void OpenMenu(bool a_cancelUserMeasurement = false);
	/// Closes the main menu and any active CSX Editor surface as one UI session.
	void CloseMenu();
	/** Stages only explicit UI preference edits, separately from measurement overrides. */
	bool SetUIPreferences(const json& a_patch);
	/** Saves staged UI preferences atomically; failed or busy saves remain pending. */
	bool SaveUIPreferences();
	bool HasPendingUIPreferences() const { return !pendingUIPreferences.empty(); }

	/** @brief Translates raw Skyrim input events into the internal key event queue. */
	void ProcessInputEvents(RE::InputEvent* const* a_events);
	/** Explains a rejected assignment or a saved binding reserved for RenderDoc. */
	const char* GetHotkeyBindingError(const std::vector<InputCombo>& a_binding) const;
	/** Retained legacy bindings need visible feedback until the user reassigns them. */
	bool HasReservedHotkeyBindings() const;
	/** Clears transient rejection feedback after an edit, reload or menu close. */
	void ClearHotkeyBindingError() { rejectedHotkeyBinding = nullptr; }
	/** @brief Records raw DirectInput wheel movement before Skyrim quantizes it. */
	void RecordDirectInputWheelDelta(std::int32_t a_delta);
	bool ShouldSwallowInput();
	bool ShouldBlockAllGameInput();
	bool IsPreviewFlying();
	std::string BuildFontSignature(float baseFontSize) const;

public:
	// Input handling flags (made public for InputEventHandler access)
	bool settingToggleKey = false;
	bool settingSkipCompilationKey = false;
	bool settingsEffectsToggle = false;
	bool settingNeuralRenderingToggleKey = false;
	bool settingOverlayToggleKey = false;
	bool settingShaderBlockPrevKey = false;  // Debug: capture shader block prev key
	bool settingShaderBlockNextKey = false;  // Debug: capture shader block next key
	bool settingCSEditorToggleKey = false;   // CSX Editor toggle key
	bool settingScreenshotKey = false;       // Screenshot capture key

	// Font caching (made public for ThemeManager and OverlayRenderer access)
	// Marked mutable because they're cache fields that may be updated from const methods
	float cachedFontSize = ThemeManager::Constants::DEFAULT_FONT_SIZE;  // Tracks whether font has been modified and may require reloading
	mutable std::string cachedFontName = "Jost/Jost-Regular.ttf";       // Tracks whether font file has changed and may require reloading
	std::array<std::string, static_cast<size_t>(FontRole::Count)> cachedFontFilesByRole = []() {
		std::array<std::string, static_cast<size_t>(FontRole::Count)> files{};
		auto setFile = [&files](FontRole role, std::string value) {
			files[static_cast<size_t>(role)] = std::move(value);
		};
		setFile(FontRole::Body, "Jost/Jost-Regular.ttf");
		setFile(FontRole::Title, "Jost/Jost-Regular.ttf");
		setFile(FontRole::Heading, "Jost/Jost-Regular.ttf");
		setFile(FontRole::Subheading, "Jost/Jost-Regular.ttf");
		setFile(FontRole::Subtext, "Jost/Jost-Regular.ttf");
		return files;
	}();
	mutable std::array<float, static_cast<size_t>(FontRole::Count)> cachedFontPixelSizesByRole = {};
	std::string cachedFontSignature;
	mutable std::array<ImFont*, static_cast<size_t>(FontRole::Count)> loadedFontRoles = {};

	// Deferred reload systems (public for SettingsTabRenderer access)
	bool pendingFontReload = false;
	bool pendingIconReload = false;

	// Display size tracking for cross-session resolution change detection
	float2 lastDisplaySize{};
	bool resetLayout = false;
	/** Queue menu-only recovery for the render thread, even while closed or locked. */
	void RequestLayoutReset() { pendingLayoutReset.store(true); }
	/** Whether recovery is waiting for the next overlay frame. */
	bool IsLayoutResetPending() const { return pendingLayoutReset.load(); }

	// Used for resetting input keys to solve alt-tab stuck issue
	std::atomic<bool> focusChanged = false;
	void OnFocusChanged();

	struct Constants
	{
		static constexpr std::uint16_t KEY_PRESSED_MASK = 0x8000;
	};

	// UI icon textures
	struct UIIcon
	{
		ID3D11ShaderResourceView* texture = nullptr;
		ImVec2 size = ImVec2(32.0f, 32.0f);

		void Release()
		{
			if (texture) {
				texture->Release();
				texture = nullptr;
			}
		}
	};
	struct UIIcons
	{
		UIIcon saveSettings;
		UIIcon loadSettings;
		UIIcon deleteSettings;
		UIIcon clearCache;
		UIIcon logo;                  // New logo icon
		UIIcon search;                // Search icon for search bars
		UIIcon featureSettingRevert;  // Feature revert settings icon
		UIIcon applyToGame;           // Apply changes to game icon (CSX Editor)
		UIIcon pauseTime;             // Pause time icon (CSX Editor)
		UIIcon undo;                  // Undo icon (CSX Editor)
		UIIcon freeCamera;            // Free camera preview icon (CSX Editor)
		UIIcon playMode;              // Play mode preview icon (CSX Editor)

		// Social media/external link icons
		UIIcon faultier;
		UIIcon discord;

		// Category icons
		UIIcon characters;
		UIIcon display;
		UIIcon foliage;
		UIIcon lighting;
		UIIcon sky;
		UIIcon landscape;
		UIIcon water;
		UIIcon debug;
		UIIcon materials;
		UIIcon postProcessing;
	} uiIcons;

	struct ThemeSettings
	{
		struct FontRoleSettings
		{
			std::string Family;
			std::string Style;
			std::string File;
			float SizeScale = 1.0f;
		};

		float FontSize = ThemeManager::Constants::DEFAULT_FONT_SIZE;
		std::string FontName = "Jost/Jost-Regular.ttf";         // Default font file name (legacy)
		float GlobalScale = REL::Module::IsVR() ? -0.5f : 0.f;  // Legacy theme zoom, used only when menu zoom has not been saved.
		std::array<FontRoleSettings, static_cast<size_t>(FontRole::Count)> FontRoles = []() {
			std::array<FontRoleSettings, static_cast<size_t>(FontRole::Count)> roles{};
			auto setRole = [&roles](FontRole role, std::string family, std::string style, std::string file, float sizeScale) {
				auto index = static_cast<size_t>(role);
				roles[index].Family = std::move(family);
				roles[index].Style = std::move(style);
				roles[index].File = std::move(file);
				roles[index].SizeScale = sizeScale;
			};

			setRole(FontRole::Body, "Jost", "Regular", "Jost/Jost-Regular.ttf", 1.0f);
			setRole(FontRole::Title, "Jost", "Regular", "Jost/Jost-Regular.ttf", 1.0f);
			setRole(FontRole::Heading, "Jost", "Regular", "Jost/Jost-Regular.ttf", 1.0f);
			setRole(FontRole::Subheading, "Jost", "Regular", "Jost/Jost-Regular.ttf", 1.0f);
			setRole(FontRole::Subtext, "Jost", "Regular", "Jost/Jost-Regular.ttf", 0.9f);

			return roles;
		}();

		bool UseSimplePalette = false;       // DEPRECATED: No longer affects behavior. UI now shows both Simple and Advanced controls.
		bool ShowActionIcons = true;         // whether to show action buttons as icons
		bool UseMonochromeIcons = false;     // whether to use monochrome (white) action icons with text color tinting
		bool UseMonochromeLogo = false;      // whether to use monochrome CSX logo
		bool ShowFooter = true;              // whether to show the footer with game version/GPU info
		float TooltipHoverDelay = 0.5f;      // tooltip hover delay in seconds
		bool BackgroundBlurEnabled = false;  // enable background blur effect
		MenuUI::SurfaceOpacity SurfaceOpacity;
		// Scrollbar opacity settings
		struct ScrollbarOpacitySettings
		{
			float Background = 0.0f;     // Background of the scrollbar area
			float Thumb = 0.5f;          // The draggable thumb/grip
			float ThumbHovered = 0.75f;  // Thumb when hovered
			float ThumbActive = 0.9f;    // Thumb when being dragged
		} ScrollbarOpacity;
		struct PaletteColors
		{
			ImVec4 Background = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Background);
			ImVec4 Text = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Text);
			// Separated border controls for better theming granularity
			ImVec4 WindowBorder = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::WindowBorder);  // Outer window borders
			ImVec4 FrameBorder = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::FrameBorder);    // Button, slider, input field backgrounds
			ImVec4 Separator = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Separator);        // Internal separators and dividers
			ImVec4 ResizeGrip = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::ResizeGrip);      // Window resize grips
		} Palette;
		struct StatusPaletteColors
		{
			ImVec4 Disable = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Disable);
			ImVec4 Error = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Error);
			ImVec4 Warning = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Warning);
			ImVec4 RestartNeeded = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::RestartNeeded);
			ImVec4 CurrentHotkey = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::CurrentHotkey);
			ImVec4 SuccessColor = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Success);
			ImVec4 InfoColor = MenuUI::ThemePalette::As<ImVec4>(MenuUI::ThemePalette::Info);
		} StatusPalette;
		struct FeatureHeadingColors
		{
			ImVec4 ColorDefault{ 0.92f, 0.91f, 0.86f, 1.0f };
			ImVec4 ColorHovered{ 0.92f, 0.91f, 0.86f, 1.0f };
			float MinimizedFactor = 0.7f;    // 70% of original alpha for when the header is minimized
			float FeatureTitleScale = 1.5f;  // Scale multiplier for feature title text in settings tab
		} FeatureHeading;

		ImGuiStyle Style = []() {
			ImGuiStyle style = {};
			style.Alpha = 1.0f;
			style.DisabledAlpha = 0.55f;
			style.WindowBorderSize = 2.0f;
			style.ChildBorderSize = 0.0f;
			style.FrameBorderSize = 1.0f;
			style.WindowPadding = { 10.0f, 8.0f };
			style.WindowRounding = 8.0f;
			style.IndentSpacing = 10.0f;
			style.FramePadding = { 7.0f, 5.0f };
			style.CellPadding = { 8.0f, 3.0f };
			style.ItemSpacing = { 6.0f, 7.0f };
			style.ItemInnerSpacing = { 6.0f, 4.0f };
			style.FrameRounding = 5.0f;
			style.TabRounding = 5.0f;
			style.ScrollbarRounding = 8.0f;
			style.ScrollbarSize = 11.0f;
			style.GrabRounding = 5.0f;
			style.GrabMinSize = 12.0f;
			return std::move(style);
		}();
		// Entries ordered to match imgui 1.92+ ImGuiCol_ enum (62 entries).
		std::array<ImVec4, ImGuiCol_COUNT> FullPalette = {
			ImVec4(0.92f, 0.91f, 0.86f, 1.00f),     // [0]  Text
			ImVec4(0.52f, 0.51f, 0.48f, 0.58f),     // [1]  TextDisabled
			ImVec4(0.035f, 0.038f, 0.040f, 0.94f),  // [2]  WindowBg
			ImVec4(0.045f, 0.047f, 0.048f, 0.24f),  // [3]  ChildBg
			ImVec4(0.050f, 0.052f, 0.052f, 0.96f),  // [4]  PopupBg
			ImVec4(0.42f, 0.40f, 0.35f, 0.80f),     // [5]  Border
			ImVec4(0.0f, 0.0f, 0.0f, 0.0f),         // [6]  BorderShadow
			ImVec4(0.095f, 0.100f, 0.102f, 0.88f),  // [7]  FrameBg
			ImVec4(0.230f, 0.190f, 0.110f, 0.92f),  // [8]  FrameBgHovered
			ImVec4(0.340f, 0.250f, 0.110f, 0.96f),  // [9]  FrameBgActive
			ImVec4(0.030f, 0.033f, 0.035f, 0.92f),  // [10] TitleBg
			ImVec4(0.075f, 0.070f, 0.055f, 0.96f),  // [11] TitleBgActive
			ImVec4(0.030f, 0.033f, 0.035f, 0.76f),  // [12] TitleBgCollapsed
			ImVec4(0.052f, 0.052f, 0.050f, 0.92f),  // [13] MenuBarBg
			ImVec4(0.045f, 0.047f, 0.048f, 0.00f),  // [14] ScrollbarBg
			ImVec4(0.240f, 0.210f, 0.145f, 0.30f),  // [15] ScrollbarGrab
			ImVec4(0.410f, 0.320f, 0.140f, 0.50f),  // [16] ScrollbarGrabHovered
			ImVec4(0.640f, 0.460f, 0.150f, 0.80f),  // [17] ScrollbarGrabActive
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [18] CheckMark
			ImVec4(0.98f, 0.73f, 0.22f, 0.82f),     // [19] SliderGrab
			ImVec4(1.00f, 0.82f, 0.34f, 1.00f),     // [20] SliderGrabActive
			ImVec4(0.210f, 0.160f, 0.075f, 0.72f),  // [21] Button
			ImVec4(0.340f, 0.250f, 0.100f, 0.88f),  // [22] ButtonHovered
			ImVec4(0.470f, 0.340f, 0.120f, 0.96f),  // [23] ButtonActive
			ImVec4(0.190f, 0.150f, 0.075f, 0.62f),  // [24] Header
			ImVec4(0.340f, 0.250f, 0.100f, 0.82f),  // [25] HeaderHovered
			ImVec4(0.470f, 0.340f, 0.120f, 0.94f),  // [26] HeaderActive
			ImVec4(0.34f, 0.33f, 0.30f, 0.62f),     // [27] Separator
			ImVec4(0.98f, 0.73f, 0.22f, 0.74f),     // [28] SeparatorHovered
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [29] SeparatorActive
			ImVec4(0.78f, 0.74f, 0.64f, 0.70f),     // [30] ResizeGrip
			ImVec4(0.90f, 0.78f, 0.48f, 0.85f),     // [31] ResizeGripHovered
			ImVec4(1.00f, 0.85f, 0.34f, 0.95f),     // [32] ResizeGripActive
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [33] InputTextCursor
			ImVec4(0.420f, 0.300f, 0.110f, 0.92f),  // [34] TabHovered
			ImVec4(0.060f, 0.058f, 0.052f, 0.92f),  // [35] Tab
			ImVec4(0.250f, 0.185f, 0.085f, 0.96f),  // [36] TabSelected
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [37] TabSelectedOverline
			ImVec4(0.030f, 0.033f, 0.035f, 0.86f),  // [38] TabDimmed
			ImVec4(0.120f, 0.095f, 0.055f, 0.92f),  // [39] TabDimmedSelected
			ImVec4(0.98f, 0.73f, 0.22f, 0.45f),     // [40] TabDimmedSelectedOverline
			ImVec4(0.98f, 0.73f, 0.22f, 0.42f),     // [41] DockingPreview
			ImVec4(0.0f, 0.0f, 0.0f, 0.0f),         // [42] DockingEmptyBg
			ImVec4(0.82f, 0.80f, 0.72f, 1.00f),     // [43] PlotLines
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [44] PlotLinesHovered
			ImVec4(1.00f, 0.64f, 0.18f, 0.90f),     // [45] PlotHistogram
			ImVec4(1.00f, 0.80f, 0.34f, 1.00f),     // [46] PlotHistogramHovered
			ImVec4(0.135f, 0.105f, 0.060f, 0.88f),  // [47] TableHeaderBg
			ImVec4(0.34f, 0.33f, 0.30f, 1.00f),     // [48] TableBorderStrong
			ImVec4(0.34f, 0.33f, 0.30f, 0.70f),     // [49] TableBorderLight
			ImVec4(0.0f, 0.0f, 0.0f, 0.0f),         // [50] TableRowBg
			ImVec4(0.98f, 0.73f, 0.22f, 0.055f),    // [51] TableRowBgAlt
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [52] TextLink
			ImVec4(0.98f, 0.73f, 0.22f, 0.35f),     // [53] TextSelectedBg
			ImVec4(0.34f, 0.33f, 0.30f, 0.70f),     // [54] TreeLines
			ImVec4(1.00f, 0.64f, 0.18f, 1.00f),     // [55] DragDropTarget
			ImVec4(1.00f, 0.64f, 0.18f, 0.18f),     // [56] DragDropTargetBg
			ImVec4(1.00f, 0.64f, 0.18f, 1.00f),     // [57] UnsavedMarker
			ImVec4(0.98f, 0.73f, 0.22f, 1.00f),     // [58] NavCursor
			ImVec4(0.92f, 0.91f, 0.86f, 0.70f),     // [59] NavWindowingHighlight
			ImVec4(0.0f, 0.0f, 0.0f, 0.40f),        // [60] NavWindowingDimBg
			ImVec4(0.0f, 0.0f, 0.0f, 0.45f),        // [61] ModalWindowDimBg
		};
	};

	static const ThemeSettings::FontRoleSettings& GetDefaultFontRole(FontRole role);

	// Named-map palette serialization (resilient to ImGui enum changes)
	static void PaletteToJson(json& themeJson, const std::array<ImVec4, ImGuiCol_COUNT>& palette);
	static void PaletteFromJson(const json& themeJson, std::array<ImVec4, ImGuiCol_COUNT>& palette);

	struct Settings
	{
		std::vector<InputCombo> ToggleKey = { InputCombo::Keyboard(VK_END) };
		std::vector<InputCombo> SkipCompilationKey = { InputCombo::Keyboard(VK_ESCAPE) };
		std::vector<InputCombo> EffectToggleKey = { InputCombo::Keyboard(VK_MULTIPLY) };                               // toggle all effects
		std::vector<InputCombo> OverlayToggleKey = { InputCombo::Keyboard(VK_F10) };                                   // Global overlay toggle key for all overlays
		std::vector<InputCombo> ShaderBlockPrevKey = { InputCombo::Keyboard(VK_PRIOR) };                               // Debug: cycle backward through shaders (PageUp)
		std::vector<InputCombo> ShaderBlockNextKey = { InputCombo::Keyboard(VK_NEXT) };                                // Debug: cycle forward through shaders (PageDown)
		std::vector<InputCombo> CSEditorToggleKey = { InputCombo::Keyboard(VK_SHIFT), InputCombo::Keyboard(VK_END) };  // CSX Editor toggle key
		std::vector<InputCombo> NeuralRenderingToggleKey{};
		std::vector<InputCombo> ScreenshotKey = { InputCombo::Keyboard(VK_SNAPSHOT) };  // Screenshot capture key
		bool EnableShaderBlocking = false;                                              // Enable shader blocking hotkeys for debugging
		bool FirstTimeSetupCompleted = false;                                           // Track if first-time setup has been completed
		bool SkipClearCacheConfirmation = false;                                        // Skip confirmation dialog when clearing shader cache
		bool SmartClearShaderCacheDefault = false;                                      // Plain-click clears active shaders; Shift-click selects the other clear scope
		bool BackgroundShaderCompilationOnBoot = false;                                 // Load the menu immediately and compile shaders in the background on boot
		bool ShowCompilationHUDInVR = false;                                            // Opt in to shader compilation status in the HMD; desktop status is unaffected
		bool AutoHideFeatureList = false;                                               // Auto-hide left feature list panel, show on hover
		bool HideOverviewTabs = false;                                                  // Open detail settings directly while retaining session navigation.
		bool SkipConstraintWarning = false;                                             // Skip popup when a setting change creates new constraints
		bool RequireShiftToDock = true;                                                 // Require holding Shift to dock windows
		bool UseResolutionFont = true;                                                  // When true, runtime font size scales with screen resolution; when persisted to theme files, FontSize is zeroed for backward compatibility
		float GlobalScale = ThemeManager::Constants::DEFAULT_GLOBAL_SCALE;              // UI zoom exponent, saved independently of theme appearance.
		ThemeSettings Theme;
		std::string SelectedThemePreset = "";  // Currently selected theme preset (empty = custom/user theme)
	};
	const ThemeSettings& GetTheme() const { return settings.Theme; }  // Provide read-only access to the Theme.
	Settings& GetSettings() { return settings; }                      // Provide access to settings for other components
	const Settings& GetSettings() const { return settings; }
	winrt::com_ptr<IDXGIAdapter3> GetDXGIAdapter3() const { return dxgiAdapter3; }  // Provide access to dxgiAdapter3
	ThemeSettings::FontRoleSettings& GetFontRoleSettings(FontRole role) { return settings.Theme.FontRoles[static_cast<size_t>(role)]; }
	const ThemeSettings::FontRoleSettings& GetFontRoleSettings(FontRole role) const { return settings.Theme.FontRoles[static_cast<size_t>(role)]; }
	ImFont* GetFont(FontRole role) const { return loadedFontRoles[static_cast<size_t>(role)]; }

	void SelectFeatureMenu(const std::string& featureName);
	bool overlayVisible = false;

public:
	// Move KeyEvent struct here
	class CharEvent : public RE::InputEvent
	{
	public:
		uint32_t keyCode;  // 18 (ascii code)
	};
	struct KeyEvent
	{
		explicit KeyEvent(const RE::ButtonEvent* a_event) :
			keyCode(a_event->GetIDCode()),
			device(a_event->GetDevice()),
			eventType(a_event->GetEventType()),
			value(a_event->Value()),
			heldDownSecs(a_event->HeldDuration()),
			thumbstickX(0.0f),
			thumbstickY(0.0f) {}

		explicit KeyEvent(const CharEvent* a_event) :
			keyCode(a_event->keyCode),
			device(a_event->GetDevice()),
			eventType(a_event->GetEventType()),
			value(0),
			heldDownSecs(0),
			thumbstickX(0.0f),
			thumbstickY(0.0f) {}

		explicit KeyEvent(const RE::ThumbstickEvent* a_event) :
			keyCode(0),  // For thumbstick events, keyCode/value are replaced by x/y floats
			device(a_event->GetDevice()),
			eventType(a_event->GetEventType()),
			value(0),
			heldDownSecs(0),
			thumbstickX(a_event->xValue),
			thumbstickY(a_event->yValue)
		{}
		// For thumbstick events, keyCode/value are replaced by x/y floats
		uint32_t keyCode;
		RE::INPUT_DEVICE device;
		RE::INPUT_EVENT_TYPE eventType;
		float value = 0;
		float heldDownSecs = 0;
		float thumbstickX = 0.0f;
		float thumbstickY = 0.0f;
		[[nodiscard]] constexpr bool IsPressed() const noexcept { return value > 0.0F; }
		[[nodiscard]] constexpr bool IsRepeating() const noexcept { return heldDownSecs > 0.0F; }
		[[nodiscard]] constexpr bool IsDown() const noexcept { return IsPressed() && (heldDownSecs == 0.0F); }
		[[nodiscard]] constexpr bool IsHeld() const noexcept { return IsPressed() && IsRepeating(); }
		[[nodiscard]] constexpr bool IsUp() const noexcept { return (value == 0.0F) && IsRepeating(); }
	};
	// VR overlay input and cursor helpers
	void ProcessVROverlayInput();

private:
	/// Synchronizes idle-camera ownership after UI input and before any rendering early return.
	void UpdateIdleCameraSuppression();
	Util::VanityCameraSuppressionLease vanityCameraSuppression;
	std::atomic<bool> pendingLayoutReset = false;
	bool layoutResetKeyHeld = false;
	bool resetMenuDocking = false;
	void ApplyPendingLayoutReset();
	Settings settings;
	json settingsDirtyBaseline = json::object();
	json pendingUIPreferences = json::object();
	json savedThemeSnapshot;
	json CaptureThemeSnapshot() const;
	void ResetThemeDirtyState();
	mutable std::atomic<bool> themeDirtyCheckRequested{ true };
	mutable bool themeDirty = true;
	mutable bool themeDirtyCheckFailed = false;
	bool settingsDirtyBaselineInitialized = false;
	bool settingsDirty = false;
	std::unordered_set<std::string> dirtySettingsSections;
	bool settingsDirtyCheckRequested = false;
	std::string settingsSaveMessage;
	bool settingsSaveMessageIsError = false;

	bool CaptureCurrentSettingsSnapshot(json& a_snapshot);
	bool EnsureSettingsDirtyBaseline();
	void UpdateSettingsDirtyState();
	void UpdateDirtySettingsSections(const json& currentSettings);

	std::string cachedIniPath;  // io.IniFilename must point to a string that lives for the duration of the runtime

	// Menu navigation
	std::string pendingFeatureSelection;  // Feature to select on next frame

	// Input event handling
	std::vector<KeyEvent> _keyEventQueue;
	mutable std::shared_mutex _inputEventMutex;
	std::atomic<std::int64_t> _directInputWheelDelta = 0;

	// Suppress release actions after a combo fires or a modified capture key is pressed,
	// including when the user releases its modifiers before the capture key.
	std::unordered_set<uint32_t> _comboFiredKeys;
	const std::vector<InputCombo>* rejectedHotkeyBinding = nullptr;
	bool escapeConsumed = false;

	Menu() = default;
	void LoadHotkeys(json& a_json);
	bool TryAssignHotkey(std::vector<InputCombo>& a_binding, std::vector<InputCombo> a_proposed);

	void DrawGeneralSettings();
	void DrawAdvancedSettings();
	void DrawDisableAtBootSettings();
	void DrawFooter();

	void addToEventQueue(KeyEvent e);
	void ProcessInputEventQueue();
	bool ConsumeNestedEscape(bool a_down, bool a_up);
	bool IsCapturingHotkeyInput() const;
	winrt::com_ptr<IDXGIAdapter3> dxgiAdapter3;
};
