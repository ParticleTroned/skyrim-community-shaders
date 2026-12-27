#pragma once

#include "Buffer.h"
#include "Features/VR/MenuPositioningPolicy.h"
#include "Features/VR/MenuPresentationState.h"
#include "Features/VR/OpenVRDetection.h"
#include "Features/VR/OverlayComputeShader.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include "Features/VRDepthCullingEnablePolicy.h"
#include "Menu.h"
#include "OverlayFeature.h"
#include "Utils/DeviceContextState.h"
#include "Utils/Input.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <d3d11.h>
#include <d3d11_1.h>
#include <imgui_impl_dx11.h>
#include <limits>
#include <magic_enum/magic_enum.hpp>
#include <openvr.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <winrt/base.h>

using namespace DirectX::SimpleMath;

namespace RE
{
	class BSOpenVR;
}

namespace VRDepthCullingTemporal
{
	enum class Mode;
}

// Backwards compatibility aliases
using ControllerDevice = InputDeviceType;
using ButtonCombo = InputCombo;

/**
 * @brief Main VR feature class providing VR-specific optimizations and overlay UI system
 *
 * This class extends OverlayFeature to provide comprehensive VR support including:
 * - Performance optimizations (depth buffer culling, occlusion culling)
 * - VR overlay system for in-game UI interaction
 * - Controller input processing and button combo mapping
 * - Overlay positioning and manipulation (HMD-relative, controller-relative, fixed world)
 * - Drag-and-drop overlay repositioning
 *
 * The VR class follows the singleton pattern and integrates with the OpenVR API
 * to provide seamless VR experience within the CSX framework.
 *
 * @example
 * ```cpp
 * // Get the VR singleton instance
 * VR* vr = VR::GetSingleton();
 *
 * // Check if VR is supported
 * if (vr->SupportsVR()) {
 *     // Configure VR settings
 *     vr->settings.EnableDepthBufferCulling = true;
 *     vr->settings.VRMenuScale = 1.75f;
 * }
 * ```
 */
struct VR : OverlayFeature
{
public:
	//=============================================================================
	// NESTED TYPES AND CONSTANTS
	//=============================================================================

	/**
	 * @brief Configuration constants for VR feature defaults and limits
	 *
	 * These constants define the default values and valid ranges for various
	 * VR settings to ensure consistent behavior and prevent invalid configurations.
	 */
	struct Config
	{
		static constexpr int kOverlayWidth = 1920;
		static constexpr int kOverlayHeight = 1080;
		static constexpr float kOverlayAspect = static_cast<float>(kOverlayHeight) / static_cast<float>(kOverlayWidth);
		// The baseline panel aspect reserves headroom before extending its lower edge.
		static constexpr float kHMDMenuHeightScale = 1.4f;
		static constexpr float kHMDMenuAspect = kOverlayAspect * kHMDMenuHeightScale;
		// A square HMD canvas lets square desktop windows use their full height.
		static constexpr int kHMDOverlayWidth = kOverlayWidth;
		static constexpr int kHMDOverlayHeight = kHMDOverlayWidth;
		static constexpr float kHMDOverlayAspect = static_cast<float>(kHMDOverlayHeight) / static_cast<float>(kHMDOverlayWidth);
		// Preserve the original headset pixel proportions as the shared canvas grows.
		static constexpr float kHMDOverlayReferenceAspect = kOverlayAspect * 1.5f;

		/** Preserve the in-scene menu dimensions used by SteamVR's scaled overlays. */
		static inline Matrix CreateOverlayScaleMatrix(float scale, float aspect = kOverlayAspect)
		{
			const auto extent = WandSurfaceGeometry::GetNativeOverlayExtent(scale, scale, scale * aspect, aspect);
			return Matrix::CreateScale(extent.width, extent.height, scale);
		}

		/** Preserve HMD text and control proportions independently of canvas height. */
		static constexpr float GetHMDOverlayTransformHeight(float scale)
		{
			return scale * kHMDOverlayReferenceAspect;
		}

		/** Preserve the in-scene HMD surface around the saved menu center. */
		static inline Matrix CreateHMDOverlayScaleMatrix(float scale)
		{
			const auto extent = WandSurfaceGeometry::GetNativeOverlayExtent(
				scale, scale, GetHMDOverlayTransformHeight(scale), kHMDOverlayAspect);
			return Matrix::CreateScale(extent.width, extent.height, scale);
		}

		static constexpr float kDefaultMenuScale = 1.6f;      ///< Default overlay scale factor
		static constexpr float kMinMenuScale = 1.5f;          ///< Minimum allowed overlay scale
		static constexpr float kMaxMenuScale = 2.0f;          ///< Maximum allowed overlay scale
		static constexpr float kMinMenuOffset = -5.0f;        ///< Minimum configurable overlay offset in metres
		static constexpr float kMaxMenuOffset = 5.0f;         ///< Maximum configurable overlay offset in metres
		static constexpr float kDefaultComboTimeout = 3.0f;   ///< Default timeout for button combos (seconds)
		static constexpr float kDefaultMouseDeadzone = 0.1f;  ///< Default thumbstick deadzone for mouse input
		static constexpr float kDefaultMouseSpeed = 10.0f;    ///< Default mouse speed multiplier
		static constexpr float kDefaultWandAimPitchTrimDegrees = 0.0f;
		static constexpr float kMinWandAimPitchTrimDegrees = -90.0f;
		static constexpr float kMaxWandAimPitchTrimDegrees = 90.0f;
		static constexpr int kDefaultAutoHideSeconds = 30;  ///< Default auto-hide timeout for overlay messages
		static constexpr int kMaxAutoHideSeconds = 300;     ///< Maximum auto-hide timeout (5 minutes)
		static constexpr float kMinStereoBlendDepthSigma = 0.001f;
		static constexpr float kMaxStereoBlendDepthSigma = 0.1f;
		static constexpr float kDefaultStereoBlendDepthSigma = 0.01f;
		static constexpr float kMinStereoBlendMaxFactor = 0.0f;
		static constexpr float kMaxStereoBlendMaxFactor = 0.25f;
		static constexpr float kDefaultStereoBlendMaxFactor = 0.05f;
		static constexpr float kMinStereoBlendColorThreshold = 0.0f;
		static constexpr float kMaxStereoBlendColorThreshold = 0.2f;
		static constexpr float kDefaultStereoBlendColorThreshold = 0.02f;

		// Default HMD overlay offset values (in meters, relative to HMD)
		static constexpr float kDefaultHMDOffsetX = 0.26f;   ///< Default horizontal offset from HMD
		static constexpr float kDefaultHMDOffsetY = -0.04f;  ///< Default vertical offset from HMD
		static constexpr float kMinMenuDistance = VRMenuPositioningPolicy::MinDistance;
		static constexpr float kMaxMenuDistance = VRMenuPositioningPolicy::MaxDistance;
		static constexpr float kDefaultHMDOffsetZ = -VRMenuPositioningPolicy::DefaultDistance;  ///< Default depth offset from HMD

		// Default controller overlay offset values (in meters, relative to controller)
		static constexpr float kDefaultControllerOffsetX = 0.22f;  ///< Default horizontal offset from controller
		static constexpr float kDefaultControllerOffsetY = 0.15f;  ///< Default vertical offset from controller
		static constexpr float kDefaultControllerOffsetZ = 0.20f;  ///< Default depth offset from controller

		[[nodiscard]] static float SanitizeMenuOffset(float a_value, float a_fallback) noexcept
		{
			return std::isfinite(a_value) ?
			           std::clamp(a_value, kMinMenuOffset, kMaxMenuOffset) :
			           a_fallback;
		}
	};

	//=============================================================================
	// FEATURE BASE CLASS OVERRIDES
	//=============================================================================

	virtual inline std::string GetName() override { return "VR"; }
	virtual inline std::string GetShortName() override { return "VR"; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Configure headset field of view, depth culling, and stereo rendering.",
			{ "Shared field-of-view mask and per-effect coverage",
				"Separate exterior and interior depth-culling settings",
				"Stereo image adjustments",
				"Menu placement and controller bindings are in Settings",
				"Headset and controller diagnostics are in Dev Tools" }
		};
	}

	virtual void SetupResources() override;
	virtual void ClearShaderCache() override;
	virtual bool SupportsVR() override { return true; }
	virtual bool IsCore() const override { return true; }

	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;
	virtual void EarlyPrepass() override;

	void UpdateDepthBufferCulling();
	/** Select one effective depth-culling policy and synchronize persisted toggles. */
	void SetDepthCullingMode(VRDepthCullingTemporal::Mode a_mode);
	/** Return the effective policy represented by the persisted toggles. */
	[[nodiscard]] VRDepthCullingTemporal::Mode GetDepthCullingMode() const;
	/** Select Legacy when enabled, or Advanced when disabled. */
	void SetDepthCullingLegacyMode(bool a_enabled);
	/** Normalize persisted toggles and publish one effective temporal policy. */
	void ApplyDepthCullingMode();
	void TryApplyDepthBufferCullingCacheRefresh();
	void DrawStereoBlend();
	bool EnsureStereoBlendResources();
	static bool AnyScreenSpaceEffectActive();

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual void DrawSettings() override;
	/** Draw runtime-gated interface controls without depending on VR rendering enablement. */
	static void DrawMenuInterfaceSettings();
	static void DrawControlInterfaceSettings();
	static void DrawDesktopInterfaceSettings();
	static void DrawInterfaceDiagnostics();
	/** Keep controller recording attached to the Settings control panel that opened it. */
	void DrawComboRecordingPopup();
	/** Queue navigation to the FOV tab; return false when VR settings are unavailable. */
	bool OpenFovSettings();
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override;
	virtual bool IsPerformanceCostMeasurementEnabled() const override;
	/** Preserve requested optimizations while their runtime prerequisites are unavailable. */
	bool IsPerformanceToggleEnabled() const override;
	virtual bool UsesTotalPerformanceCostMeasurement() const override { return true; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Preserves the selected culling quality when toggling runtime optimizations. */
	void SetPerformanceToggleEnabled(bool a_enabled) override;
	bool AreSettingsEnabled() const override { return true; }  // Input, placement and rendering have separate switches.
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;

	virtual std::string_view GetCategory() const override { return FeatureCategories::kDisplay; }

	//=============================================================================
	// OVERLAY FEATURE OVERRIDES
	//=============================================================================

	virtual void DrawOverlay() override;
	virtual bool IsOverlayVisible() const override;

	//=============================================================================
	// SETTINGS STRUCTURE
	//=============================================================================

	/**
	 * @brief Configuration settings for the VR feature
	 *
	 * This structure contains all user-configurable settings for VR functionality,
	 * including performance optimizations, overlay positioning, input mapping, and
	 * visual customization options. Settings are automatically validated and clamped
	 * to valid ranges when loaded or modified.
	 */
	struct Settings
	{
		/** Compare authored values without serialization or normalization. */
		bool operator==(const Settings&) const = default;
		static constexpr uint32_t kButtonBY = 1;
		static constexpr uint32_t kButtonGrip = 2;
		static constexpr uint32_t kButtonXA = 7;
		static constexpr uint32_t kButtonJoystickTrigger = 32;

		// Performance optimization settings
		bool EnableDepthBufferCullingExterior = true;  ///< Enable native depth culling outdoors
		bool EnableDepthBufferCullingInterior = true;  ///< Enable native depth culling indoors
		bool DepthCullingLegacyMode = false;           ///< Use native results without temporal pose capture or recovery
		float MinOccludeeBoxExtentExterior = VRDepthCullingEnablePolicy::kDefaultMinimumExtent;
		float MinOccludeeBoxExtentInterior = VRDepthCullingEnablePolicy::kDefaultMinimumExtent;

		// Post-composite VR stereo consistency pass. Default-off because it is a global final-color blend.
		bool EnableStereoBlend = false;
		float StereoBlendDepthSigma = Config::kDefaultStereoBlendDepthSigma;
		float StereoBlendMaxFactor = Config::kDefaultStereoBlendMaxFactor;
		float StereoBlendColorThreshold = Config::kDefaultStereoBlendColorThreshold;

		// Foveated detail budgets. These use the active Upscaling FOV profile.
		bool EnableLightingFoveation = true;
		bool EnableLightingFoveationHardCutoff = false;
		bool EnableSSRFoveation = true;
		bool EnableSSRFoveationHardCutoff = false;
		bool EnableWaterParallaxFoveation = true;
		bool EnableWaterParallaxFoveationHardCutoff = false;
		bool EnableWetternessFoveation = true;
		bool EnableWetternessFoveationHardCutoff = false;
		bool EnableDynamicCubemapFoveation = true;
		bool EnableDynamicCubemapVisibilityThrottle = false;

		// VR Menu Overlay positioning settings
		bool UnlockMenuPositionAndSize = false;         ///< Allow edits to desktop and headset menu placement
		float VRMenuScale = Config::kDefaultMenuScale;  ///< Scale factor for overlay UI (1.5-2.0)
		int VRMenuPositioningMethod = 1;                ///< 0 = HMD relative, 1 = Fixed world position

		/**
		 * @brief Defines how overlays are attached and positioned in VR space
		 */
		enum class OverlayAttachMode
		{
			HMDOnly = 0,         ///< Overlay attached to HMD only
			ControllerOnly = 1,  ///< Overlay attached to controller only
			Both = 2,            ///< Overlay can be attached to both HMD and controller
			None = 3             ///< Overlay display disabled
		};
		OverlayAttachMode attachMode = OverlayAttachMode::HMDOnly;              ///< Current overlay attachment mode
		ControllerDevice VRMenuAttachController = ControllerDevice::Secondary;  ///< Which controller to attach overlay to

		// HMD overlay offset settings (in meters)
		float VRMenuOffsetX = Config::kDefaultHMDOffsetX;  ///< Horizontal offset from HMD
		float VRMenuOffsetY = Config::kDefaultHMDOffsetY;  ///< Vertical offset from HMD
		float VRMenuOffsetZ = Config::kDefaultHMDOffsetZ;  ///< Depth offset from HMD

		// Controller overlay offset settings (in meters)
		float VRMenuControllerOffsetX = Config::kDefaultControllerOffsetX;  ///< Horizontal offset from controller
		float VRMenuControllerOffsetY = Config::kDefaultControllerOffsetY;  ///< Vertical offset from controller
		float VRMenuControllerOffsetZ = Config::kDefaultControllerOffsetZ;  ///< Depth offset from controller

		// Input and interaction settings
		bool VRMenuControllerDiagnosticsTestMode = false;     ///< Enable controller diagnostics mode
		float mouseDeadzone = Config::kDefaultMouseDeadzone;  ///< Thumbstick deadzone for mouse input (0.0-1.0)
		float mouseSpeed = Config::kDefaultMouseSpeed;        ///< Mouse speed multiplier (0.1-50.0)

		enum class MenuOverlayPath
		{
			Auto = 0,
			IVROverlay = 1,
			InScene = 2
		};
		MenuOverlayPath menuOverlayPath = MenuOverlayPath::Auto;  ///< Runtime path used to present the menu in the headset
		bool KeepDesktopWindowFocusedForVRMenu = true;            ///< Check current placement periodically and restore centering and foreground only when needed
		bool StabilizeRenderScaleDesktopMirror = false;           ///< Publish render-scale eye outputs to the desktop mirror

		// CSX menu navigation settings
		bool UseRuntimeDefaultMenuNavigation = false;                             ///< Retain automatic mouse navigation only when explicitly saved
		bool EnableWandPointing = true;                                           ///< True uses wand/ray-cast navigation, false uses mouse/thumbstick navigation
		bool ShowBothWandLasers = false;                                          ///< Show both tracked beams; one hand owns each drag
		float WandAimPitchTrimDegrees = Config::kDefaultWandAimPitchTrimDegrees;  ///< Optional local pitch trim after resolving the runtime aim component

		// Visual customization
		std::array<float, 4> dragHighlightColor = { 1.0f, 1.0f, 0.0f, 0.3f };  ///< RGBA color for drag highlight

		static std::vector<ButtonCombo> DefaultVRMenuOpenKeys()
		{
			return {
				ButtonCombo::Primary(kButtonXA),
				ButtonCombo::Primary(kButtonBY)
			};
		}

		static std::vector<ButtonCombo> DefaultVRMenuCloseKeys()
		{
			return {
				ButtonCombo::Both(kButtonGrip)
			};
		}

		static std::vector<ButtonCombo> DefaultVROverlayOpenKeys()
		{
			return {};
		}

		static std::vector<ButtonCombo> DefaultVROverlayCloseKeys()
		{
			return {};
		}

		// Key binding configurations
		std::vector<ButtonCombo> VRMenuOpenKeys = DefaultVRMenuOpenKeys();        ///< Button combos to open VR menu
		std::vector<ButtonCombo> VRMenuCloseKeys = DefaultVRMenuCloseKeys();      ///< Button combos to close VR menu
		std::vector<ButtonCombo> VROverlayOpenKeys = DefaultVROverlayOpenKeys();  ///< Button combos to show the Performance Overlay
		std::vector<ButtonCombo> VRNeuralRenderingToggleKeys{};
		std::vector<ButtonCombo> VROverlayCloseKeys = DefaultVROverlayCloseKeys();  ///< Button combos to hide the Performance Overlay

		// General interaction settings
		float comboTimeout = Config::kDefaultComboTimeout;       ///< Timeout for button combo sequences (1.0-10.0 seconds)
		int kAutoHideSeconds = Config::kDefaultAutoHideSeconds;  ///< Auto-hide timeout for overlay messages (>0 shows overlay, <=0 hides it)
		bool EnableDragToReposition = false;                     ///< Allow drag-and-drop overlay repositioning

		float VRMenuAutoResetDistance = 1000.0f;  // Default: 1000 units ÃƒÂ¢Ã¢â‚¬Â°Ã‹â€  14.3 meters

		/**
		 * @brief Validates if the current menu scale is within acceptable range
		 * @return true if scale is between kMinMenuScale and kMaxMenuScale
		 */
		bool IsMenuScaleValid() const
		{
			return VRMenuScale >= Config::kMinMenuScale && VRMenuScale <= Config::kMaxMenuScale;
		}

		/**
		 * @brief Validates if the current attach mode is valid
		 * @return true if attach mode is within valid enum range
		 */
		bool IsAttachModeValid() const
		{
			return attachMode >= OverlayAttachMode::HMDOnly && attachMode <= OverlayAttachMode::None;
		}

		/**
		 * @brief Clamps all settings to their valid ranges
		 *
		 * This method ensures all numeric settings are within acceptable bounds,
		 * automatically correcting any out-of-range values that might have been
		 * loaded from configuration files or set programmatically.
		 */
		void ClampToValidRanges()
		{
			MinOccludeeBoxExtentExterior = VRDepthCullingEnablePolicy::SanitizeMinimumExtent(MinOccludeeBoxExtentExterior);
			MinOccludeeBoxExtentInterior = VRDepthCullingEnablePolicy::SanitizeMinimumExtent(MinOccludeeBoxExtentInterior);
			VRMenuScale = std::isfinite(VRMenuScale) ?
			                  std::clamp(VRMenuScale, Config::kMinMenuScale, Config::kMaxMenuScale) :
			                  Config::kDefaultMenuScale;
			VRMenuPositioningMethod = std::clamp(VRMenuPositioningMethod, 0, 1);
			attachMode = static_cast<OverlayAttachMode>(std::clamp(
				static_cast<int>(attachMode),
				static_cast<int>(OverlayAttachMode::HMDOnly),
				static_cast<int>(OverlayAttachMode::None)));
			VRMenuAttachController = static_cast<ControllerDevice>(std::clamp(
				static_cast<int>(VRMenuAttachController),
				static_cast<int>(ControllerDevice::Primary),
				static_cast<int>(ControllerDevice::Secondary)));
			VRMenuOffsetX = Config::SanitizeMenuOffset(VRMenuOffsetX, Config::kDefaultHMDOffsetX);
			VRMenuOffsetY = Config::SanitizeMenuOffset(VRMenuOffsetY, Config::kDefaultHMDOffsetY);
			VRMenuOffsetZ = -VRMenuPositioningPolicy::SanitizeDistance(-VRMenuOffsetZ);
			VRMenuControllerOffsetX = Config::SanitizeMenuOffset(VRMenuControllerOffsetX, Config::kDefaultControllerOffsetX);
			VRMenuControllerOffsetY = Config::SanitizeMenuOffset(VRMenuControllerOffsetY, Config::kDefaultControllerOffsetY);
			VRMenuControllerOffsetZ = Config::SanitizeMenuOffset(VRMenuControllerOffsetZ, Config::kDefaultControllerOffsetZ);
			mouseDeadzone = std::clamp(mouseDeadzone, 0.0f, 1.0f);
			mouseSpeed = std::clamp(mouseSpeed, 0.1f, 50.0f);
			WandAimPitchTrimDegrees = std::isfinite(WandAimPitchTrimDegrees) ?
			                              std::clamp(WandAimPitchTrimDegrees, Config::kMinWandAimPitchTrimDegrees, Config::kMaxWandAimPitchTrimDegrees) :
			                              Config::kDefaultWandAimPitchTrimDegrees;
			comboTimeout = std::clamp(comboTimeout, 1.0f, 10.0f);
			kAutoHideSeconds = std::clamp(kAutoHideSeconds, 0, Config::kMaxAutoHideSeconds);
			menuOverlayPath = std::clamp(menuOverlayPath, MenuOverlayPath::Auto, MenuOverlayPath::InScene);
			StereoBlendDepthSigma = std::clamp(StereoBlendDepthSigma, Config::kMinStereoBlendDepthSigma, Config::kMaxStereoBlendDepthSigma);
			StereoBlendMaxFactor = std::clamp(StereoBlendMaxFactor, Config::kMinStereoBlendMaxFactor, Config::kMaxStereoBlendMaxFactor);
			StereoBlendColorThreshold = std::clamp(StereoBlendColorThreshold, Config::kMinStereoBlendColorThreshold, Config::kMaxStereoBlendColorThreshold);
		}
	};

	Settings settings;  ///< Current VR configuration settings

	//=============================================================================
	// VR-SPECIFIC PUBLIC API
	//=============================================================================

	void UpdateVROverlayPosition();
	bool UseFixedWorldMenuPositioning() const;
	/** Require a valid fixed-world anchor before HMD rendering or pointer hits. */
	[[nodiscard]] bool IsHMDMenuPlacementReady() const;
	/** Return the saved headset presentation mode or the status-overlay mode. */
	[[nodiscard]] Settings::OverlayAttachMode GetEffectiveMenuAttachMode() const;
	/** Return the controller selected for the effective headset presentation. */
	[[nodiscard]] ControllerDevice GetEffectiveMenuAttachController() const;
	/** Return the saved menu scale or the status-overlay default. */
	[[nodiscard]] float GetEffectiveMenuScale() const;
	/** Compensate HMD overlay dimensions for distance, preserving apparent size. */
	[[nodiscard]] float GetEffectiveHMDMenuScale() const;
	/** Set bounded HMD distance and recenter a fixed-world menu after an edit. */
	void SetMenuDistance(float a_metres);
	/** Restore menu placement and desktop geometry without changing rendering settings. */
	void ResetMenuLayout();
	/** Beam visibility follows tracked hands independently of menu intersections. */
	[[nodiscard]] bool ShouldShowWandBeam(ControllerDevice a_controller) const;
	/** Return the saved HMD-relative offset or the status-overlay default. */
	[[nodiscard]] Vector3 GetEffectiveHMDMenuOffset() const;
	/** Return the controller-relative offset for the effective presentation. */
	[[nodiscard]] Vector3 GetEffectiveControllerMenuOffset() const;
	/** Allow or prevent placement edits without changing saved values or the anchor. */
	void SetMenuLayoutUnlocked(bool a_unlocked);
	void UpdateVROverlayControllerPosition();

	void ProcessVREvents(std::vector<Menu::KeyEvent>& vrEvents);

	// Wand pointing methods
	enum class OverlayType
	{
		HMD,
		Controller
	};
	/** Keep OpenComposite poses rigid; its native quad size comes only from overlay width. */
	[[nodiscard]] DirectX::XMFLOAT2 GetNativeMenuTransformScale(OverlayType type) const;
	struct PresentedMenuSurface
	{
		Vector3 topLeft = Vector3::Zero;
		Vector3 topRight = Vector3::Zero;
		Vector3 bottomLeft = Vector3::Zero;
		bool valid = false;
	};
	bool ComputeWandIntersection(vr::TrackedDeviceIndex_t controllerIndex, ImVec2& outUV);
	bool ComputeWandIntersectionForOverlayType(OverlayType type, vr::TrackedDeviceIndex_t controllerIndex, ImVec2& outUV);
	void PublishPresentedMenuSurface(OverlayType type, const Matrix& worldMatrix);
	bool TryGetPresentedMenuSurface(OverlayType type, PresentedMenuSurface& outSurface) const;
	void InvalidatePresentedMenuSurfaces();
	/** Record only a compositor-accepted copy that contains the menu for this eye. */
	void RecordInSceneMenuPresentation(vr::EVREye eye);
	/** Test the previous completed stereo frame before suppressing the engine pointer. */
	bool HasRecentMenuPresentation(OverlayType type) const;
	ControllerDevice GetWandPointingControllerDevice() const;
	vr::TrackedDeviceIndex_t GetWandPointingControllerIndex() const;
	void UpdateCursorFromWandPointing(bool a_forceCursorUpdate = false, ControllerDevice a_preferredController = ControllerDevice::Both);
	bool UpdateWandPoseOwnershipSignal();
	bool IsWandControllerIntersecting(ControllerDevice a_controller) const;
	bool TryCaptureWandController(ControllerDevice a_controller);
	void ReleaseWandControllerCapture(ControllerDevice a_controller);
	/**
	 * @brief Returns the wand that generated this ImGui frame's left click.
	 * @return Both when the click has no unambiguous VR provenance.
	 */
	[[nodiscard]] ControllerDevice GetImGuiLeftClickWandController() const;
	/** @brief Discards click provenance when ImGui's queued input events are discarded. */
	void DiscardQueuedImGuiClickOwners();
	void TriggerWandHaptic(ControllerDevice a_controller, float a_duration);
	void UpdateWandHoverFeedback();
	void ResetWandPointingRuntimeState();
	/** Refresh the optional OCU pointer once per UI frame before processing trigger input. */
	void RefreshOCUPointerState();
	/** Retain tracked menu hands for first-click handover and preserve drag capture. */
	void UpdateOCUPointerOwnership();
	/** Release the optional runtime lease when the menu or input source closes. */
	void ReleaseOCUPointerState();
	/** Queue a wand button edge with the cursor position and owning controller. */
	void QueueWandMouseButton(ControllerDevice a_controller, int a_button, bool a_down);
	/** Validate wand tracking and consume optional OCU triggers before ImGui dispatch. */
	void ProcessOCUPointerInput();
	/** Current beam colour in unpremultiplied sRGB, shared with OCU when available. */
	[[nodiscard]] ImVec4 GetWandPointerColor(ControllerDevice a_controller = ControllerDevice::Both) const;
	/** Matching cursor core colour for the same idle or pressed pointer state. */
	[[nodiscard]] ImVec4 GetWandPointerDotColor() const;
	/** Dispatch a newly pressed menu shortcut once; consume its activating event. */
	bool UpdateOverlayMenuStateFromInput(bool a_allowActivation);
	/** Tests a binding against the current physical controller states. */
	bool IsControllerComboPressed(const std::vector<ButtonCombo>& a_combos) const;
	/** Latches every input event; only a fresh press may activate the binding. */
	void UpdateNeuralRenderingToggleFromInput(bool a_allowActivation);
	void ProcessVRButtonEvent(const Menu::KeyEvent& event);
	void UpdateControllerState(const Menu::KeyEvent& event);
	void ProcessThumbstickScroll(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, ImGuiIO& io);
	void ProcessThumbstickScrollMouseNavigation(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, ImGuiIO& io);
	void ProcessControllerInputForWandPointingPath(bool testMode, float mouseDeadzone, ImGuiIO& io);
	void ProcessControllerInputForMouseNavigationPath(bool testMode, float mouseDeadzone, float mouseSpeed, ImGuiIO& io);
	void ProcessControllerInputForImGui();
	void ResetComboRecordingState();
	void ReleaseMenuImGuiInputState();
	void ResetMenuInputRuntimeState();
	/** Whether a headset controller currently owns menu pointer input. */
	bool IsMenuPointerInHeadset() const;
	/** Render-thread predicate for replacing only the native beam at an active CSX target. */
	bool ShouldSuppressNativeMenuPointer(const RE::BSGeometry* a_geometry) const;
	void RequestFixedWorldMenuReanchor();

	void EnsureOverlayInitialized();
	void DestroyOverlay();
	/** @brief Resolves the active VR canvas, clearing dimensions for desktop fallback. */
	bool GetMenuCanvasSize(uint32_t& a_width, uint32_t& a_height) const;
	void RecreateOverlayTexturesIfNeeded(bool needsControllerTexture = true);
	void SubmitOverlayFrame();
	void SubmitCaptureIndicator(bool a_visible);
	void HideOverlaysIfPresent();
	/** @brief Reconcile desktop placement on its owner thread without waiting on other callers. */
	void UpdateMenuDesktopWindowManagement(bool force = false);
	/** @brief Restore desktop z-order when the owner can run; retain ownership otherwise. */
	void ReleaseMenuDesktopWindowManagement();

	/**
	 * @brief Context for rendering VR overlays with render target management
	 */
	struct OverlayRenderContext
	{
		vr::IVROverlay* gameOverlay;
		vr::IVROverlay* cleanOverlay;
		RE::BSOpenVR* openvr;
		ID3D11RenderTargetView* oldRTV = nullptr;
		float clearColor[4] = { 0, 0, 0, 0 };

		bool IsValid() const;

		void SaveRenderTarget()
		{
			globals::d3d::context->OMGetRenderTargets(1, &oldRTV, nullptr);
		}

		void RestoreRenderTarget()
		{
			globals::d3d::context->OMSetRenderTargets(1, &oldRTV, nullptr);
			if (oldRTV) {
				oldRTV->Release();
				oldRTV = nullptr;
			}
		}

		void RenderToTexture(ID3D11RenderTargetView* targetRTV)
		{
			globals::d3d::context->OMSetRenderTargets(1, &targetRTV, nullptr);
			globals::d3d::context->ClearRenderTargetView(targetRTV, clearColor);
			ImGui::Render();
			ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		}
	};

	void SubmitHMDOverlay(OverlayRenderContext& context);
	void SubmitControllerOverlay(OverlayRenderContext& context);
	void HideAllOverlays(vr::IVROverlay* gameOverlay);
	bool ShouldShowAutoHideOverlay() const;
	void MarkAutoHideOverlayPresented();
	bool ShouldPresentOverlayInHeadset() const;
	bool ShouldUseInSceneOverlay() const;
	bool ShouldRenderCaptureIndicatorInScene() const
	{
		return IsOpenCompositeRuntime() && captureIndicatorVisible.load(std::memory_order_acquire);
	}
	bool CanOpenMenuFromWorld() const;

	void UpdateOverlayDrag();
	bool CanPerformDrag();
	void UpdateActiveDrag();
	void TryStartNewDrag();
	void SetFixedOverlayToCurrentHMD();
	void UpdateFixedWorldPositioning();
	void UpdateFixedWorldPositioning(const Matrix& a_hmdWorld);
	bool ShouldHighlightOverlayWindow() const { return overlayDragState.dragging; }

	//=============================================================================
	// PUBLIC MEMBER VARIABLES
	//=============================================================================

	// OpenVR overlay handles and DirectX 11 rendering resources
	vr::VROverlayHandle_t menuOverlayHandle = vr::k_ulOverlayHandleInvalid;
	vr::VROverlayHandle_t menuControllerOverlayHandle = vr::k_ulOverlayHandleInvalid;
	vr::VROverlayHandle_t captureIndicatorOverlayHandle = vr::k_ulOverlayHandleInvalid;
	std::atomic_bool captureIndicatorVisible{ false };
	winrt::com_ptr<ID3D11Texture2D> captureIndicatorTexture;
	winrt::com_ptr<ID3D11Texture2D> menuTexture;
	winrt::com_ptr<ID3D11RenderTargetView> menuRTV;
	winrt::com_ptr<ID3D11ShaderResourceView> menuSamplingSRV;
	winrt::com_ptr<ID3D11Texture2D> menuControllerTexture;
	winrt::com_ptr<ID3D11RenderTargetView> menuControllerRTV;
	winrt::com_ptr<ID3D11ShaderResourceView> menuControllerSamplingSRV;
	mutable double autoHideOverlayStartTimeSecs = 0.0;  ///< Starts after the welcome frame can first reach the headset

	// Post-composite stereo blend resources, created lazily when the advanced option is enabled.
	winrt::com_ptr<ID3D11ComputeShader> stereoBlendCS;
	eastl::unique_ptr<Texture2D> stereoBlendCopyTex = nullptr;
	eastl::unique_ptr<ConstantBuffer> stereoBlendCB = nullptr;

	struct alignas(16) StereoBlendCB
	{
		float FrameDim[2];
		float RcpFrameDim[2];
		float DepthSigma;
		float MaxBlendFactor;
		float ColorDiffThreshold;
		float pad;
	};
	STATIC_ASSERT_ALIGNAS_16(StereoBlendCB);

	// Engine hook integration points
	bool* gDepthBufferCulling = nullptr;
	float* gMinOccludeeBoxExtent = nullptr;
	std::atomic<bool> depthCullingCacheRefreshPending = false;
	std::atomic<bool> depthCullingCacheRefreshCompleted = false;

	// VR Controller state and logging
	struct VRControllerEventLog
	{
		int device;
		int keyCode;
		int value;
		bool pressed;
		double heldTime;
		std::string heldSource;
		float thumbstickX = 0.0f;
		float thumbstickY = 0.0f;
		std::string controllerRole;
	};

	std::vector<VRControllerEventLog> vrControllerEventLog;
	RE::VRControllerState primaryControllerState;
	RE::VRControllerState secondaryControllerState;
	bool lastKnownLeftHandedMode = false;

	struct OverlayWorldPosition
	{
		Matrix m = Matrix::Identity;
		bool initialized = false;
	} fixedWorldOverlayPosition;
	bool fixedWorldOverlayReanchorRequested = true;

	struct OverlayDragState
	{
		bool dragging = false;
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		bool isPrimary = false;
		bool isSecondary = false;
		Matrix initialControllerMatrix = Matrix::Identity;
		Matrix initialOverlayMatrix = Matrix::Identity;
		Matrix grabOffset = Matrix::Identity;
		bool intersecting = false;

		enum class DragMode
		{
			None,
			FixedWorld,
			HMD,
			Controller
		} mode = DragMode::None;

		Vector3 smoothedDelta = Vector3::Zero;
		Vector3 initialHMDOffset = Vector3::Zero;
		Vector3 initialControllerOffset = Vector3::Zero;
		float initialHMDScale = 1.0f;
		Matrix startControllerMatrix = Matrix::Identity;
	} overlayDragState;

	struct ComboSequence
	{
		std::vector<uint32_t> sequence;
		double startTime = 0.0;
		size_t currentIndex = 0;
		bool active = false;
	};
	ComboSequence menuOpenCombo;
	ComboSequence menuCloseCombo;

	enum class ComboType
	{
		None,
		MenuOpen,
		MenuClose,
		OverlayOpen,
		OverlayClose,
		NeuralRenderingToggle
	};

	std::array<bool, 4> menuBindingHeld{};
	bool neuralRenderingToggleHeld = false;
	bool isCapturingCombo = false;
	ComboType currentComboType = ComboType::None;
	const char* currentComboName = nullptr;
	std::vector<ButtonCombo> recordedCombo;
	double comboStartTime = 0.0;
	double comboTimeout = 3.0;

	// Button controller recording state for UI settings
	std::unordered_map<uint32_t, ControllerDevice> recordingButtonControllers;

	bool desktopWindowManagementApplied = false;
	bool desktopWindowWasTopmost = false;
	bool desktopWindowManagementReleasePending = false;
	HWND desktopWindowManagedHandle = nullptr;
	double nextDesktopWindowManagementCheckSecs = 0.0;

	// OpenVR runtime and compatibility information
	VRDetection::OpenVRDetectionResult openVRInfo;

	RE::NiPoint3 savedPlayerWorldPos = RE::NiPoint3();  // Used for auto-reset distance check

	// Wand pointing state
	struct WandIntersectionState
	{
		bool isIntersecting = false;
		bool isActivelyDrivingCursor = false;
		bool usingAimComponent = false;
		bool usingOCUPointer = false;
		std::uint64_t ocuFrameId = 0;
		bool usingPresentedSurface = false;
		ImVec2 uvCoordinates = ImVec2(0.0f, 0.0f);
		OverlayType overlayType = OverlayType::HMD;
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		Vector3 rayOrigin = Vector3::Zero;
		Vector3 rayDirection = Vector3::Zero;
	} wandState;
	struct WandHandState
	{
		bool poseValid = false;
		bool isIntersecting = false;
		bool moved = false;
		bool hasScreenPosition = false;
		bool usingAimComponent = false;
		bool usingOCUPointer = false;
		bool ocuOwnsInput = false;
		bool ocuTriggerDown = false;
		bool ocuTriggerEligible = false;
		std::uint64_t ocuTriggerSequence = 0;
		std::uint64_t ocuOwnershipGeneration = 0;
		bool usingPresentedSurface = false;
		ImVec2 uvCoordinates = ImVec2(0.0f, 0.0f);
		ImVec2 screenPosition = ImVec2(0.0f, 0.0f);
		OverlayType overlayType = OverlayType::HMD;
		vr::TrackedDeviceIndex_t controllerIndex = vr::k_unTrackedDeviceIndexInvalid;
		Vector3 rayOrigin = Vector3::Zero;
		Vector3 rayDirection = Vector3::Zero;
		Vector3 beamEndpoint = Vector3::Zero;
		float hitDistance = (std::numeric_limits<float>::max)();
	};
	std::array<WandHandState, 2> wandHandStates{};
	bool ocuPointerAvailable = false;
	bool ocuPointerValid = false;
	std::uint64_t ocuPointerGeneration = 0;
	std::uint64_t ocuPointerFrameId = 0;
	std::uint32_t ocuPointerOwnedHands = 0;
	std::array<PresentedMenuSurface, 2> presentedMenuSurfaces{};
	VRMenuPresentation::State menuPresentation;
	ControllerDevice activeWandController = ControllerDevice::Both;
	ControllerDevice capturedWandController = ControllerDevice::Both;
	std::uint32_t lastWandHoveredID = 0;
	ControllerDevice lastWandHoveredController = ControllerDevice::Both;

	bool customVRCursorVisible = false;
	ImVec2 customVRCursorPos = ImVec2(-FLT_MAX, -FLT_MAX);
	OverlayType customVRCursorOverlayType = OverlayType::HMD;

	struct InSceneResources
	{
		winrt::com_ptr<ID3D11DeviceContext1> immediateContext;
		std::unique_ptr<Util::IsolatedDeviceContextState> overlayContextState;
		winrt::com_ptr<ID3D11VertexShader> vs;
		winrt::com_ptr<ID3D11PixelShader> ps;
		winrt::com_ptr<ID3D11InputLayout> inputLayout;
		winrt::com_ptr<ID3D11Buffer> vb;
		winrt::com_ptr<ID3D11Buffer> ib;
		winrt::com_ptr<ID3D11Buffer> cb;
		winrt::com_ptr<ID3D11BlendState> blendState;
		winrt::com_ptr<ID3D11DepthStencilState> depthState;
		winrt::com_ptr<ID3D11RasterizerState> rasterizerState;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		winrt::com_ptr<ID3D11ShaderResourceView> menuSRV;
		winrt::com_ptr<ID3D11ShaderResourceView> menuControllerSRV;
		VROverlayCompute::Shader submitCompositeCS;
		winrt::com_ptr<ID3D11Buffer> submitCompositeCB;
		VROverlayCompute::Shader submitIndicatorCS;
		winrt::com_ptr<ID3D11Buffer> submitIndicatorCB;
		ID3D11Texture2D* cachedMenuTexture = nullptr;
		ID3D11Texture2D* cachedMenuControllerTexture = nullptr;

		struct CachedRTV
		{
			ID3D11Texture2D* texture = nullptr;
			winrt::com_ptr<ID3D11RenderTargetView> rtv;
		};
		struct SubmitCopy
		{
			D3D11_TEXTURE2D_DESC sourceDesc{};
			D3D11_TEXTURE2D_DESC pendingSourceDesc{};
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
			bool pendingCreate = false;
			uint64_t retryAfterTick = 0;
			bool failureLogged = false;
		};
		CachedRTV cachedEyeRTVs[2];
		std::array<SubmitCopy, 2> submitCopies[2];
		std::array<std::size_t, 2> recentSubmitCopy{};
		std::array<bool, 2> preparedMenuValid{};
		std::array<OverlayType, 2> preparedMenuType{};

		bool initialized = false;
		bool submitHookInstalled = false;
	} inSceneResources;

	struct InSceneCB
	{
		Matrix wvp;
	};

	struct alignas(16) SubmitIndicatorCB
	{
		uint32_t targetSize[2];
		uint32_t dispatchOrigin[2];
		uint32_t dispatchSize[2];
		float centrePixels[2];
		float radiusPixels;
		float padding[3];
	};
	STATIC_ASSERT_ALIGNAS_16(SubmitIndicatorCB);

public:
	//=============================================================================
	// PRIVATE IMPLEMENTATION
	//=============================================================================

	void DetectOpenVRInfo();
	bool IsOpenVRCompatible() const;
	bool IsOpenCompositeRuntime() const { return openVRInfo.runtimeType == VRDetection::RuntimeType::OpenComposite; }
	bool CanUseWandPointing() const { return !settings.UseRuntimeDefaultMenuNavigation && settings.EnableWandPointing; }
	void InitInSceneResources();
	void EnsureInSceneOverlaySubmitCopyResources();
	void RenderInSceneOverlay(
		vr::EVREye eye,
		ID3D11Texture2D* targetTexture,
		const vr::VRTextureBounds_t* bounds,
		ID3D11RenderTargetView* targetRTV = nullptr,
		bool* overlayComposited = nullptr);
	/** Draw only this cover's status, reusing its cleared UAV when available. */
	void RenderLoadingStatusKeepalive(vr::EVREye eye, ID3D11Texture2D* targetTexture,
		ID3D11UnorderedAccessView* clearedUAV, const vr::VRTextureBounds_t& bounds, uint64_t coverEpoch);
	/** Attribute this frame's status draw list to its cover, or clear it with zero. */
	void MarkLoadingStatusDrawn(uint64_t a_epoch) { loadingStatusDrawEpoch = a_epoch; }
	void CompositeInSceneOverlaySubmitTexture(
		vr::EVREye eye,
		ID3D11Texture2D* targetTexture,
		ID3D11UnorderedAccessView* targetUAV,
		const D3D11_TEXTURE2D_DESC& targetDesc,
		const vr::VRTextureBounds_t* bounds,
		bool* overlayComposited = nullptr);
	void CompositeCaptureIndicatorSubmitTexture(
		ID3D11UnorderedAccessView* targetUAV,
		const D3D11_TEXTURE2D_DESC& targetDesc,
		const vr::VRTextureBounds_t* bounds,
		bool* indicatorComposited = nullptr);
	bool PrepareInSceneOverlaySubmitTexture(vr::EVREye eye, const vr::Texture_t* inputTexture, const vr::VRTextureBounds_t* bounds, vr::Texture_t& outputTexture);
	bool InstallSubmitHook(bool a_enableProcessing = true);
	bool GetGripPressed(bool isLeft, bool isRight) const;

private:
	std::atomic_flag desktopWindowManagementBusy{};
	/** @brief Restore desktop state while holding desktopWindowManagementBusy. */
	void ReleaseMenuDesktopWindowManagementImpl();
	uint64_t loadingStatusDrawEpoch = 0;
	std::atomic<uint64_t> loadingStatusTextureEpoch{ 0 };
	void DrawComboRecordingContents();
};
