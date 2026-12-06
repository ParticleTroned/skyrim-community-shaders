#pragma once

#include <d3d11.h>
#include <filesystem>
#include <imgui.h>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <winrt/base.h>

using json = nlohmann::json;

/**
 * @brief Manages hot-swappable theme system for CSX menu
 *
 * THEME JSON SCHEMA:
 * ==================
 * Theme files use JSON format with the following structure:
 *
 * {
 *   "DisplayName": "Human-readable theme name",
 *   "Description": "Theme description",
 *   "Version": "1.0.0",
 *   "Author": "Your name",
 *   "Theme": {
 *     "FontSize": 27.0,                    // Base font size (16-108px range)
 *     "FontName": "Jost/Jost-Regular.ttf", // Legacy font path (use FontRoles instead)
 *     "GlobalScale": 0.0,                   // Legacy zoom fallback; saved menu zoom takes precedence
 *
 *     // Font Role System (4 roles: Body, Heading, Subheading, Subtitle)
 *     "FontRoles": [
 *       { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
 *       { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
 *       { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 },
 *       { "Family": "Jost", "Style": "Regular", "File": "Jost/Jost-Regular.ttf", "SizeScale": 1.0 }
 *     ],
 *
 *     "TooltipHoverDelay": 0.5,            // Seconds before tooltip appears
 *     "ShowActionIcons": true,             // Show icons on action buttons
 *
 *     // Simple color palette (6 key colors)
 *     "Palette": {
 *       "Background": [0.03, 0.03, 0.03, 0.39],  // Window background RGBA
 *       "Text": [1.0, 1.0, 1.0, 1.0],            // Primary text color
 *       "WindowBorder": [0.5, 0.5, 0.5, 0.8],    // Outer window borders
 *       "FrameBorder": [0.4, 0.4, 0.4, 0.7],     // Button/input borders
 *       "Separator": [0.5, 0.5, 0.5, 0.6],       // Divider lines
 *       "ResizeGrip": [0.6, 0.6, 0.6, 0.8]       // Window resize handle
 *     },
 *
 *     // Status indicator colors
 *     "StatusPalette": {
 *       "Disable": [0.5, 0.5, 0.5, 1.0],         // Disabled elements
 *       "Error": [1.0, 0.4, 0.4, 1.0],           // Error messages
 *       "Warning": [1.0, 0.6, 0.2, 1.0],         // Warning messages
 *       "RestartNeeded": [0.4, 1.0, 0.4, 1.0],   // Restart required indicator
 *       "CurrentHotkey": [1.0, 1.0, 0.0, 1.0],   // Active hotkey highlight
 *       "SuccessColor": [0.0, 1.0, 0.0, 1.0],    // Success messages
 *       "InfoColor": [0.2, 0.6, 1.0, 1.0]        // Info messages
 *     },
 *
 *     // Feature header styling
 *     "FeatureHeading": {
 *       "ColorDefault": [0.8, 0.8, 0.8, 1.0],    // Default header color
 *       "ColorHovered": [0.6, 0.6, 0.6, 1.0],    // Hovered header color
 *       "MinimizedFactor": 0.7                    // Alpha multiplier when minimized
 *     },
 *
 *     // Scrollbar transparency
 *     "ScrollbarOpacity": {
 *       "Background": 0.0,                        // Scrollbar track alpha
 *       "Thumb": 0.5,                             // Scroll handle alpha
 *       "ThumbHovered": 0.75,                     // Hovered handle alpha
 *       "ThumbActive": 0.9                        // Dragged handle alpha
 *     },
 *
 *     // ImGui style settings (spacing, rounding, etc.)
 *     "Style": {
 *       "WindowBorderSize": 2.0,
 *       "WindowPadding": [8.0, 8.0],
 *       "WindowRounding": 12.0,
 *       "FrameRounding": 4.0,
 *       // ... see ImGuiStyle for all available fields
 *     },
 *
 *     // Named color map (resilient to ImGui enum changes)
 *     "Colors": { "Text": [r,g,b,a], "WindowBg": [r,g,b,a], ... }
 *     // Legacy: positional array (auto-migrated on load)
 *     "FullPalette": [ [r,g,b,a], [r,g,b,a], ... ]
 *   }
 * }
 *
 * FONT ROLE SYSTEM:
 * =================
 * Replaces legacy single-font system with semantic font roles:
 * - Role 0 (Body):       Default UI text, settings labels
 * - Role 1 (Heading):    Feature section headers
 * - Role 2 (Subheading): Subsection headers
 * - Role 3 (Subtitle):   Secondary text, descriptions
 *
 * Each role can have different font family, style, and size scale.
 * Fonts must exist in Data\SKSE\Plugins\CommunityShaders\Fonts\
 *
 * BLUR SHADER SYSTEM:
 * ===================
 * Separable Gaussian blur (horizontal + vertical passes) rendered at eighth resolution.
 * Hardcoded intensity (0.04) for consistent appearance. Toggle via BackgroundBlurEnabled.
 * Based on Unrimp rendering engine: https://github.com/cofenberg/unrimp
 *
 * MIGRATION FROM OLD CONFIGS:
 * ===========================
 * Legacy "FontName" field still supported for backward compatibility.
 * New themes should use "FontRoles" array instead.
 * Old themes without FontRoles auto-populate with defaults on load.
 *
 * Theme files location: Data\SKSE\Plugins\CommunityShaders\Themes\
 * File naming: {ThemeName}.json (e.g., "Default.json", "DragonBlood.json")
 */
class ThemeManager
{
public:
	struct ThemeInfo
	{
		std::string name;         // Filename without extension
		std::string displayName;  // Human-readable name from JSON
		std::string description;  // Theme description from JSON
		std::string filePath;     // Full path to theme file
		json themeData;           // Complete theme settings
		bool isValid = false;     // Whether theme loaded successfully

		// Metadata
		std::string version;
		std::string author;
		std::time_t lastModified = 0;
	};

	/** Resolves a fixed user size or the runtime's resolution-based automatic font size. */
	static float ResolveFontSize(const class Menu& menu);

	// Static UI helper methods
	static void SetupImGuiStyle(const class Menu& menu);
	static bool ReloadFont(const class Menu& menu, float& cachedFontSize);
	static void ForceApplyDefaultTheme();  // Force Default.json colors to ImGui (bypass hardcoded defaults)

	struct Constants
	{
		static constexpr float HOME_CARD_PADDING = 12.0f;                 // Inner padding on every side of a Home card (1080p baseline)
		static constexpr float LIST_HIGHLIGHT_HOVER_RATIO = 0.7f;         // Hover look of the list highlight, as a share of its selected strength
		static constexpr float LIST_HIGHLIGHT_SELECTED_DARKEN = 0.8f;     // Colour multiplier of the highlight once it rests on the selected row
		static constexpr float LIST_HIGHLIGHT_PRESS_DARKEN = 0.85f;       // Extra colour multiplier while the row is pressed
		static constexpr float LIST_HIGHLIGHT_PRESS_BOOST = 1.5f;         // Strength multiplier while pressed
		static constexpr float LIST_HIGHLIGHT_SNAP_ROWS = 6.0f;           // A move of more rows than this appears at the target instead of gliding
		static constexpr float ANIM_HOVER_RATE = 18.0f;                   // Hover / press colour blend speed
		static constexpr float ANIM_SELECT_RATE = 14.0f;                  // Selection highlight blend speed
		static constexpr float ANIM_EPSILON = 0.002f;                     // Blend within this of its target snaps to it
		static constexpr float ANIM_POPUP_SECONDS = 0.14f;                // Popup and palette fade / scale-in time
		static constexpr float ANIM_POPUP_GHOST_MAX_GAP_SECONDS = 0.15f;  // A closed popup only fades out if it was open this recently, so hiding the whole menu leaves no ghost
		static constexpr float ANIM_PAGE_ENTER_SECONDS = 0.18f;           // Page, feature page and Home card fade-in time
		static constexpr float ANIM_CARD_STAGGER_SECONDS = 0.04f;         // Delay added per Home card
		static constexpr float ANIM_PAGE_FADE_FROM = 0.4f;                // Page alpha at the start of that fade (never fully hidden, so there is no flash)
		static constexpr float ANIM_GLIDE_RATE = 26.0f;                   // How fast a selection highlight glides to the newly selected item (nav, palette rows), per second
		static constexpr float ANIM_SLIDER_RATE = 22.0f;                  // How fast a slider's grab glides to its value when not held, per second
		static constexpr float ANIM_SLIDER_DRAG_RATE = 50.0f;             // The same while the slider is held, so a drag still feels direct
		static constexpr float ANIM_CHECK_RATE = 50.0f;                   // How fast a check mark fades in and out, per second
		static constexpr float ANIM_CHECK_POP_FROM = 0.7f;                // Check mark size, as a share of full, at the start of its fade-in
		static constexpr float ANIM_SLIDER_SNAP_FRACTION = 0.0008f;       // A slider grab within this share of its track of the value snaps to it
		static constexpr float ANIM_SPEED_MIN = 0.5f;                     // Animation speed multiplier range (Settings > Behavior)
		static constexpr float ANIM_SPEED_MAX = 2.0f;
		static constexpr float ANIM_PULSE_PERIOD = 2.6f;           // Seconds per attention pulse
		static constexpr float NAV_SELECTED_BAR_INSET = 0.2f;      // Accent bar inset from the row's top and bottom, as a share of its height (nav and palette rows)
		static constexpr float ANIM_SELECTED_BAR_WIDTH = 3.0f;     // Accent bar on the left edge of a selected row: nav, palette, editor lists (1080p baseline)
		static constexpr float SURFACE_FILL_LIFT = 0.04f;          // Window colour lifted toward white so cards read above the page
		static constexpr float SURFACE_BORDER_ALPHA = 0.08f;       // Hairline border opacity (white)
		static constexpr float SURFACE_SHADOW_SPREAD = 6.0f;       // Floating surfaces' shadow growth (1080p baseline)
		static constexpr float SURFACE_SHADOW_ALPHA = 0.22f;       // Shadow opacity (black)
		static constexpr float SURFACE_SHADOW_OFFSET_X = 0.0f;     // Shadow sideways shift (1080p baseline)
		static constexpr float SURFACE_SHADOW_OFFSET_Y = 2.0f;     // Shadow drop (1080p baseline)
		static constexpr float SURFACE_SHADOW_OFFSET_MAX = 16.0f;  // Shadow offset range either way, each axis (1080p baseline)
		static constexpr float NAV_SELECTED_FILL_ALPHA = 0.14f;    // Accent fill behind a selected nav or palette row

		static constexpr float MIN_SCROLLBAR_SIZE = 28.0f;
		static constexpr float MAX_SCROLLBAR_SIZE = 56.0f;

		// Font size constants
		static constexpr float DEFAULT_SCREEN_HEIGHT = 1080.0f;  // Default screen resolution to use for subsequent calculations
		static constexpr float DEFAULT_FONT_RATIO = 0.025f;      // VR automatic sizing and VR theme style baseline
		static constexpr float MIN_FONT_SIZE = 16.0f;            // ~1.5% @ 1080px height
		static constexpr float MAX_FONT_SIZE = 108.0f;           // 5.0% @ 2160px height
		static constexpr float DEFAULT_FONT_SIZE = 27.0f;

		// Global scale constants
		static constexpr float DEFAULT_GLOBAL_SCALE = 0.0f;  // Default global scale for built-in themes

		// Font configuration constants
		static constexpr int FCONF_OVERSAMPLE_H = 3;              // ImGui default = 2
		static constexpr int FCONF_OVERSAMPLE_V = 2;              // ImGui default = 1
		static constexpr bool FCONF_PIXELSNAP_H = true;           // ImGui default = false
		static constexpr float FCONF_RASTERIZER_MULTIPLY = 1.1f;  // ImGui default = 1.0f

		// Header rendering constants
		static constexpr float HEADER_BASE_TEXT_SCALE = 1.7f;
		static constexpr float HEADER_BASE_ICON_MULTIPLIER = 1.85f;
		static constexpr float HEADER_FALLBACK_TEXT_SCALE = 1.5f;
		static constexpr float DOCKED_ICON_SIZE_MULTIPLIER = 1.5f;
		static constexpr float DOCKED_ICON_SPACING = 8.0f;
		static constexpr float DOCKED_RIGHT_MARGIN = 45.0f;
		static constexpr float UNDOCKED_ICON_PADDING_REDUCTION = 4.0f;
		static constexpr float DOCKED_ICON_PADDING_REDUCTION = 2.0f;

		// UI Layout constants
		static constexpr float BUTTON_PADDING = 16.0f;
		static constexpr float BUTTON_SPACING = 8.0f;
		static constexpr float OVERLAY_WINDOW_POSITION = 10.0f;
		static constexpr float FONT_CACHE_EPSILON = 0.01f;
		static constexpr float CURSOR_POSITION_PADDING = 14.0f;
		static constexpr float SEPARATOR_THICKNESS = 3.0f;
		static constexpr float UNDOCKED_ICON_ITEM_SPACING = 6.0f;
		static constexpr float POPUP_BUTTON_WIDTH = 180.0f;

		// Feature header constants
		static constexpr float DEFAULT_FEATURE_TITLE_SCALE = 1.5f;  // Default scale for feature title text

		// Auto-hide feature list constants
		static constexpr float AUTOHIDE_ACTIVATION_ZONE_WIDTH = 50.0f;  // Width of hover zone at left edge (px)
		static constexpr float AUTOHIDE_EXPAND_DELAY = 0.25f;           // Delay before expanding panel (seconds)
		static constexpr float AUTOHIDE_PANEL_WIDTH_RATIO = 0.2f;       // Ratio of window width for panel (2/10)

		// Scene settings panel constants
		static constexpr float SCENE_VALUE_INPUT_WIDTH = 240.0f;       // Width for float/int value inputs
		static constexpr float SCENE_DELETE_BUTTON_WIDTH = 40.0f;      // Width for delete (X) buttons
		static constexpr float SCENE_FEATURE_DROPDOWN_RATIO = 0.45f;   // Feature dropdown width ratio
		static constexpr float SCENE_SETTING_DROPDOWN_RATIO = 0.6f;    // Setting dropdown width ratio
		static constexpr float SCENE_VALUE_LABEL_OFFSET_RATIO = 0.5f;  // Value label right-alignment ratio

		// Search input constants
		static constexpr float FLAT_SEARCH_BASELINE_SCREEN_HEIGHT = 1440.0f;
		static constexpr float SEARCH_ICON_SIZE = 20.0f;             // Default search icon size
		static constexpr float SEARCH_ICON_ALPHA = 0.7f;             // Default search icon opacity
		static constexpr float SEARCH_ICON_OFFSET_X = 8.0f;          // Search icon offset from input edge
		static constexpr float SEARCH_INPUT_PADDING_EXTRA = 14.0f;   // Extra input padding after icon
		static constexpr float SEARCH_INPUT_FRAME_PADDING_Y = 6.0f;  // Search input vertical padding
		static constexpr float SEARCH_ICON_STROKE_RATIO = 0.11f;     // Search icon stroke thickness relative to size
		static constexpr float SEARCH_ICON_HANDLE_STROKE_RATIO = 0.105f;
		static constexpr float COMBO_SEARCH_ICON_SIZE = 16.0f;     // Icon size for search inside combos
		static constexpr float COMBO_SEARCH_ICON_ALPHA = 0.5f;     // Icon alpha for subtle appearance
		static constexpr float COMBO_SEARCH_ICON_OFFSET_X = 5.0f;  // Icon horizontal offset from input edge
		static constexpr float COMBO_SEARCH_PADDING_LEFT = 24.0f;  // Left padding to make room for icon

		// Window overlap readability constants
		static constexpr float OVERLAP_MIN_ALPHA = 0.85f;       // Background alpha when windows overlap
		static constexpr float OVERLAP_FADEIN_SPEED = 8.0f;     // Fade-in speed (units/sec)
		static constexpr float OVERLAP_FADEOUT_SPEED = 4.0f;    // Fade-out speed (units/sec)
		static constexpr float OVERLAP_ALPHA_EPSILON = 0.005f;  // Below this alpha is clamped to zero

		// Status button brightness adjustment offsets. Bright colors are darkened by the same amounts for contrast.
		static constexpr float BUTTON_MIN_COLOR_CHANNEL = 0.0f;
		static constexpr float BUTTON_MAX_COLOR_CHANNEL = 1.0f;
		static constexpr float BUTTON_HOVER_BRIGHTEN = 0.2f;
		static constexpr float BUTTON_ACTIVE_BRIGHTEN = 0.3f;
		static constexpr float BUTTON_STATUS_TEXT_HOVER_ALPHA = 0.8f;
		static constexpr float BUTTON_STATUS_TEXT_ACTIVE_ALPHA = 1.0f;
	};

	static ThemeManager* GetSingleton()
	{
		static ThemeManager instance;
		return &instance;
	}

	// Static UI helper methods

	/**
	 * @brief Discovers all theme files in the themes directory
	 * @return Number of theme files discovered
	 */
	size_t DiscoverThemes();

	/**
	 * @brief Gets list of all discovered themes
	 * @return Vector of theme information
	 */
	const std::vector<ThemeInfo>& GetThemes() const { return themes; }

	/**
	 * @brief Gets theme names for dropdown display
	 * @return Vector of theme names
	 */
	std::vector<std::string> GetThemeNames() const;

	/**
	 * @brief Loads a specific theme by name
	 * @param themeName Name of the theme to load
	 * @param themeSettings Output parameter for loaded theme settings
	 * @return True if theme was loaded successfully
	 */
	bool LoadTheme(const std::string& themeName, json& themeSettings);

	/**
	 * @brief Saves current theme settings to a new theme file
	 * @param themeName Name for the new theme file
	 * @param themeSettings Theme settings to save
	 * @param displayName Display name for the theme
	 * @param description Description for the theme
	 * @param error Receives the write or validation failure; the existing file is retained on write failure.
	 * @param overwriteExisting False for creating a new theme without replacing an existing file
	 * @return True if theme was saved successfully
	 */
	bool SaveTheme(const std::string& themeName, const json& themeSettings,
		const std::string& displayName, const std::string& description, std::string& error, bool overwriteExisting = true);

	/**
	 * @brief Gets theme info by name
	 * @param themeName Name of the theme
	 * @return Pointer to theme info or nullptr if not found
	 */
	const ThemeInfo* GetThemeInfo(const std::string& themeName) const;

	/**
	 * @brief Refreshes theme discovery (for runtime updates)
	 */
	void RefreshThemes();

	/**
	 * @brief Checks if themes have been discovered
	 */
	bool IsDiscovered() const { return discovered; }

	/**
	 * @brief Returns true if the theme name is a shipped preset
	 */
	bool IsPresetTheme(const std::string& themeName) const;

	/**
	 * @brief Gets the themes directory path
	 */
	std::filesystem::path GetThemesDirectory() const;

	/**
	 * @brief Creates default theme files if they don't exist
	 */
	void CreateDefaultThemeFiles();

private:
	ThemeManager() = default;
	~ThemeManager() = default;
	ThemeManager(const ThemeManager&) = delete;
	ThemeManager& operator=(const ThemeManager&) = delete;

	/**
	 * @brief Loads a single theme file
	 * @param filePath Path to the theme file
	 * @return Theme info if successful, nullptr otherwise
	 */
	std::unique_ptr<ThemeInfo> LoadThemeFile(const std::filesystem::path& filePath);

	/**
	 * @brief Validates theme data structure
	 * @param themeData JSON data to validate
	 * @return True if theme data is valid
	 */
	bool ValidateThemeData(const json& themeData) const;

	std::vector<ThemeInfo> themes;
	bool discovered = false;

	// Constants
	static constexpr size_t MAX_THEMES = 100;             // Prevent excessive theme loading
	static constexpr size_t MAX_FILE_SIZE = 1024 * 1024;  // 1MB max theme file size
};
