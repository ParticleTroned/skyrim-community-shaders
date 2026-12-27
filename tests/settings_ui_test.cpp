#include "FeatureSettingsScope.h"
#include "Features/GrassOptimizations/GrassPolicy.h"
#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettings.h"
#include "Features/Upscaling/NeuralRendering/GuidedReconstructionPolicy.h"
#include "Features/Upscaling/NeuralRendering/ModelResolutionPolicy.h"
#include "Menu/AdaptiveBalancePresets.h"
#include "Menu/InputPadStyle.h"
#include "Menu/Layout.h"
#include "Menu/LiveTimingFeedback.h"
#include "Menu/PerformancePage.h"
#include "Menu/PerformanceProfiles.h"
#include "Menu/PerformanceResults.h"
#include "Menu/ProfileExchange.h"
#include "Menu/ProfilerRecordingIntent.h"
#include "Menu/SectionDivider.h"
#include "Menu/SettingsActions.h"
#include "Menu/SettingsNavigation.h"
#include "Menu/SettingsPage.h"
#include "Menu/SettingsSearch.h"
#include "Menu/SurfaceOpacity.h"
#include "Menu/ThemePalette.h"
#include "PresetCompatibility.h"
#include "Presets/SettingsDomains.h"
#include "Utils/FeatureProfiling.h"
#include "Utils/NumericEntry.h"
#include "Utils/ReportPaths.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/ShellOpen.h"
#include "Utils/StringUtils.h"
#include "Utils/UIPreferences.h"
#include "Utils/UISmoothing.h"
#include "Utils/VRFrameTiming.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#define NOMINMAX
#include <Windows.h>
#include <shellapi.h>

// Input bindings are opaque to menu-layout migration; exercise the real settings serializer.
struct InputCombo
{
	int key = 0;
	static InputCombo Keyboard(int code) { return { code }; }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(InputCombo, key)
namespace ThemeManager::Constants
{
	constexpr float DEFAULT_GLOBAL_SCALE = 0.0f;
}
#include "menu_settings_under_test.h"

// Only game services are substituted. Layout, input, tabs and popups use real ImGui.
struct Feature
{
	std::string name;
	bool supportsMeasurement = true;
	bool loaded = true;
	bool hasSettings = true;
	bool settingsEnabled = true;
	bool AreSettingsEnabled() const { return settingsEnabled; }
	nlohmann::json settings = { { "Enabled", true } };
	nlohmann::json defaults = { { "Enabled", true } };
	std::string GetName() const { return name; }
	bool HasFeatureSettings() const { return hasSettings; }
	int loadFailures = 0, loads = 0, defaultsApplied = 0;
	void SaveSettings(nlohmann::json& value) const { value = settings; }
	void SaveBaseSettings(nlohmann::json& value) const { value = settings; }
	void LoadSettings(nlohmann::json& value)
	{
		++loads;
		settings = value;
		if (loadFailures > 0) {
			--loadFailures;
			throw std::runtime_error("Feature load failed");
		}
	}
	void RestoreDefaultSettings()
	{
		++defaultsApplied;
		settings = defaults;
	}
	std::string GetShortName() const { return name; }
	bool SupportsPerformanceCostMeasurement() const { return supportsMeasurement; }
	std::string GetDisplayName() const { return name; }
	std::string_view GetSettingsFooterText() const { return {}; }
	static inline std::vector<Feature*> features;
	static std::vector<Feature*> GetFeatureList() { return features; }
};

struct Profiler
{
	enum class CaptureSessionState
	{
		Idle,
		Running
	};
	struct Progress
	{
		CaptureSessionState state = CaptureSessionState::Idle;
	};
};
namespace globals
{
	namespace game
	{
		bool isVR = true;
	}
	struct FakeProfiler
	{
		bool enabled = true, initialized = true;
		const void* observer = nullptr;
		Profiler::Progress progress;
		bool HasFrameObserver() const { return observer != nullptr; }
		bool IsFrameObserver(const void* value) const { return observer == value; }
		Profiler::Progress GetBoundedCaptureProgress() const { return progress; }
		int requests = 0;
		void RequestCapture() { ++requests; }
		bool IsUserEnabled() const { return enabled; }
		bool IsInitialized() const { return initialized; }
		void SetUserEnabled(bool value) { enabled = value; }
	} profilerStorage;
	auto* profiler = &profilerStorage;
	struct FakeShaderCache
	{
		bool awaiting = false, capturing = false;
		bool IsAwaitingMenuCloseCapture() const { return awaiting; }
		bool IsCapturingActiveShaders() const { return capturing; }
	} shaderCacheStorage;
	auto* shaderCache = &shaderCacheStorage;
	struct FakeMenu
	{
		bool IsEnabled = true;
		struct Theme
		{
			struct Palette
			{
				ImVec4 InfoColor{ 1, .7f, .2f, 1 };
				ImVec4 Error{ 1, .1f, .1f, 1 };
				ImVec4 Warning{ 1, .7f, .2f, 1 };
			} StatusPalette;
		} theme;
		struct Settings
		{
			bool SkipConstraintWarning = false;
			bool FirstTimeSetupCompleted = true;
			bool HideOverviewTabs = false;
		} settings;
		Settings& GetSettings() { return settings; }
		const Theme& GetTheme() const { return theme; }
		bool dirty = false, messageError = false;
		std::string message;
		std::string destination;
		void SelectFeatureMenu(const std::string& value) { destination = value; }
		int dirtyChecks = 0;
		bool mutationAllowed = true;
		std::optional<nlohmann::json> mutationBaseline;
		bool PrepareSettingsMutation();
		bool SetUIPreferences(const nlohmann::json& patch)
		{
			if (!mutationAllowed)
				return false;
			const auto& preferences = patch.at("Menu");
			settings.SkipConstraintWarning = preferences.value("SkipConstraintWarning", settings.SkipConstraintWarning);
			return true;
		}
		bool IsSettingsSaveMessageError() const { return messageError; }
		const std::string& GetSettingsSaveMessage() const { return message; }
		bool HasUnsavedSettings() const { return dirty; }
		bool pendingPreferences = false;
		int preferenceSaves = 0;
		bool HasPendingUIPreferences() const { return pendingPreferences; }
		bool SaveUIPreferences()
		{
			++preferenceSaves;
			pendingPreferences = false;
			return true;
		}
		std::unordered_map<std::string, nlohmann::json> savedFeatures;
		bool HasUnsavedFeatureSettings(const std::string& name) const { return savedFeatures.contains(name); }
		bool CopySavedFeatureSettings(const std::string& name, nlohmann::json& value)
		{
			if (!savedFeatures.contains(name))
				return false;
			value = nlohmann::json::object();
			FeatureSettingsScope::Copy(value, nlohmann::json(savedFeatures), name);
			return true;
		}
		void CaptureFeatureMenuSettings(const std::string&, nlohmann::json&) const {}
		void ApplyFeatureMenuSettings(const std::string&, const nlohmann::json*) {}
		void RequestSettingsDirtyCheck() { ++dirtyChecks; }
		void ClearSettingsSaveResult()
		{
			message.clear();
			messageError = false;
		}
		void ReportSettingsSaveResult(bool success, std::string error)
		{
			messageError = !success;
			message = std::move(error);
		}
	} menuStorage;
	auto* menu = &menuStorage;
	struct State
	{
		enum class ConfigMode
		{
			USER,
			DEFAULT
		};
		bool blocked = false, snapshotFailure = false;
		bool startupComplete = true;
		bool startupSaveReady = true;
		bool CanSaveSettingsDuringStartup() const { return startupSaveReady; }
		bool IsStartupMenuInitializationComplete() const { return startupComplete; }
		bool developerMode = false;
		bool frameAnnotations = false, useFrameAnnotations = false;
		void LoadFrameAnnotations(nlohmann::json& advanced)
		{
#include "settings_annotations_under_test.h"
		}
		int applyFailures = 0, saves = 0, loads = 0, snapshots = 0, applies = 0;
		nlohmann::json settings{ { "current", true } };
		nlohmann::json appliedPresetSettings = nlohmann::json::object();
		bool Save()
		{
			++saves;
			menu->pendingPreferences = false;
			return true;
		}
		Feature* savedFeature = nullptr;
		bool Save(ConfigMode, Feature* feature)
		{
			savedFeature = feature;
			return true;
		}
		bool startupDisabled = false;
		std::map<std::string, bool> disabledFeatures;
		bool IsFeatureDisabled(const std::string& name) const { return startupDisabled || (disabledFeatures.contains(name) && disabledFeatures.at(name)); }
		void Load() { ++loads; }
		bool IsPersistentMutationBlocked() const { return blocked; }
		bool IsSaveLoadSafeModeActive() const { return blocked; }
		bool IsEngineSaveLoadActivityActive() const { return blocked; }
		bool isLoadingMenuOpen = false, pendingPostLoadRuntimeReset = false;
		bool IsDeveloperMode() const { return developerMode; }
		static std::filesystem::path GetConfigPath(ConfigMode) { return "SettingsDefault.json"; }
		void SaveToJson(nlohmann::json& value, bool)
		{
			++snapshots;
			if (snapshotFailure)
				throw std::runtime_error("Snapshot failed");
			value.update(appliedPresetSettings);
			value.update(settings);
			for (auto* feature : Feature::GetFeatureList())
				if (feature->loaded && feature->HasFeatureSettings())
					feature->SaveSettings(value[feature->GetName()]);
		}
		void LoadFromJson(nlohmann::json& value, bool = true)
		{
			++applies;
			appliedPresetSettings = nlohmann::json::object();
			settings = value;
			if (applyFailures > 0) {
				--applyFailures;
				throw std::runtime_error("Apply failed");
			}
		}
		bool RestoreDefaultSettings(std::string& error);
		bool CaptureSettingsSnapshot(nlohmann::json&, std::string&);
		bool ApplySettingsSnapshot(const nlohmann::json&, std::string&);
	} stateStorage;
	auto* state = &stateStorage;
	namespace features
	{
		namespace llf
		{
			struct ParticleLights
			{
				void GetConfigs() {}
			} particleLights;
		}
		struct Pointer
		{
			bool headset = false;
			bool IsMenuPointerInHeadset() const { return headset; }
		} vr;
	}
}
bool globals::FakeMenu::PrepareSettingsMutation()
{
	if (!mutationAllowed)
		return false;
	if (!mutationBaseline)
		mutationBaseline = stateStorage.settings;
	return true;
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F function;
		bool active = true;
		explicit scope_exit(F f) : function(std::move(f)) {}
		~scope_exit()
		{
			if (active)
				function();
		}
		void release() { active = false; }
	};
}
struct ProfilingRenderer
{
	static inline float timeSinceLastUpdate = 0;
	static bool RenderEnabledControl();
	struct PerformanceTimingSummary
	{
		float frameMs = 15.84f, gameGpuMs = 12.32f, gameCpuMs = 5.87f, fps = 63;
		bool hasGameGpu = true, hasGameCpu = true;
		bool vrTiming = false;
		bool openCompositeTiming = false;
		Util::VRFrameTiming::Statistics vrDisplay;
		float frameSampleMs = 0.0f, gameGpuSampleMs = 0.0f, gameCpuSampleMs = 0.0f;
		bool hasFrameSample = false, hasGameGpuSample = false, hasGameCpuSample = false;
		std::uint32_t frameCount = 0, sampleFrameCount = 0;
		std::uint64_t samplePresentId = 0, vrTimingEpoch = 0, flatTimingEpoch = 0;
	};
	static inline bool eligible = true;
	static inline bool summaryRequestedCapture = false;
	static inline bool summaryIncludedSamples = true;
	static inline int summaryReads = 0;
	static PerformanceTimingSummary CaptureFrameTimingSummary(bool requestCapture, bool includeSamples)
	{
		++summaryReads;
		summaryRequestedCapture = requestCapture;
		summaryIncludedSamples = includeSamples;
		return {};
	}
	static const char* GetProfilingDisabledReason()
	{
		if (!globals::profiler || !globals::profiler->IsInitialized())
			return "Profiler is unavailable.";
		return globals::profiler->IsUserEnabled() ? nullptr : "Profiling is off. Enable it on the main Profiling page in the sidebar.";
	}
	static bool CanProfileFeature(std::string_view name) { return eligible && (name == "FeaturePage" || Util::FeatureProfiling::Find(name)); }
	static inline int draws = 0;
	static inline int globalDraws = 0;
	static inline std::string feature;
	static inline std::function<void()> inspect;
	static void RenderStatistics()
	{
		++globalDraws;
		if (inspect)
			inspect();
	}
	static void RenderFeatureTimers(const std::string& prefix)
	{
		if (!globals::profiler)
			throw std::runtime_error("missing profiler");
		feature = prefix;
		++draws;
		if (inspect)
			inspect();
	}
};
struct PerformanceTuningRenderer
{
	static inline int draws = 0;
	static inline int globalDraws = 0;
	static inline int inactiveNotifications = 0;
	static inline bool measuring = false;
	static inline bool sceneControlled = false;
	static bool HasActiveMeasurements();
	static bool BlocksSettingsInteraction();
	static bool HasExclusiveMeasurement() { return measuring; }
	static inline std::string requestedView;
	static void SelectView(std::string_view section) { requestedView = section; }
	static const char* GetFeatureSceneControlBlockReason(Feature*) { return sceneControlled ? "Scene owns feature settings" : nullptr; }
	static bool ApplyFeatureSettingsTransaction(const std::vector<Feature*>&, const std::function<bool()>& apply, bool = false) { return apply(); }
	static inline nlohmann::json history = nlohmann::json::object();
	static nlohmann::json CaptureFeatureToggleHistory() { return history; }
	static void RestoreFeatureToggleHistory(const nlohmann::json& value) { history = value; }
	static void NotifyFeatureSettingsChanged(Feature*) {}
	static void NotifyOverviewInactive() { ++inactiveNotifications; }
	static inline std::string feature;
	static inline std::function<void()> inspect;
	static void RenderMeasurementSuite(Feature* selected = nullptr)
	{
		if (!selected) {
			++globalDraws;
			return;
		}
		feature = selected->GetShortName();
		++draws;
		if (inspect)
			inspect();
	}
	static void RenderFeaturePerformanceCounters(Feature*);
};
namespace Util
{
	namespace Text
	{
		void WrappedWarning(const char* text, ...);
		void WrappedError(const char* text, ...);
	}
	bool HoverTooltipWrapper() { return false; }
	const char* GetClearShaderCacheTooltip() { return "Clear compiled shaders"; }
	int cacheRequests = 0;
	int ResolveShaderCacheClearScope() { return 0; }
	void RequestClearShaderCacheConfirmation(int) { ++cacheRequests; }
	bool ButtonWithFlash(const char* label, ImVec2 size) { return ImGui::Button(label, size); }
	std::map<std::string, ImRect> controls;
	std::map<std::string, ImGuiHoveredFlags> tooltipFlags;
	void AddTooltip(const char* help, ImGuiHoveredFlags flags = 0)
	{
		controls[help] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
		tooltipFlags[help] = flags;
	}
	struct DisableGuard
	{
		explicit DisableGuard(bool disabled) { ImGui::BeginDisabled(disabled); }
		~DisableGuard() { ImGui::EndDisabled(); }
	};
	struct Popup
	{
		bool shown;
		explicit operator bool() const { return shown; }
		~Popup()
		{
			if (shown) {
				controls["Popup last control"] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				ImGui::EndPopup();
			}
		}
	};
	Popup CenteredPopupModal(const char* name) { return { ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_AlwaysAutoResize) }; }
	enum class ActionGlyph
	{
		SaveSettings,
		LoadSettings,
		RestoreDefaults,
		PerformanceTuning,
		Profiling
	};
	void DrawActionGlyph(ImDrawList*, ActionGlyph, ImVec2, ImVec2, ImU32) {}
	struct StyledButtonWrapper
	{
		StyledButtonWrapper(ImVec4 button, ImVec4 hover, ImVec4 active)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, button);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
		}
		~StyledButtonWrapper() { ImGui::PopStyleColor(3); }
	};
}
namespace MenuUI::SettingsSearch
{
	void NotifyControl(const char*) {}
	bool SelectNavigationChoice(const char*, int&, const char* const[], int) { return false; }
}
#include "settings_notices_under_test.h"
#include "settings_page_under_test.h"
#include "settings_widget_under_test.h"
namespace Util
{
#include "settings_uint_checkbox_under_test.h"
}
namespace MenuUI
{
#include "settings_external_actions_under_test.h"
	struct StabilizerPage
	{
		static inline bool dirty = false;
		static StabilizerPage& Get()
		{
			static StabilizerPage page;
			return page;
		}
		bool HasUnsavedChanges() const { return dirty; }
	};
}
namespace logger
{
	int errors = 0;
	template <class... Args>
	void error(Args&&...)
	{
		++errors;
	}
	template <class... Args>
	void warn(Args&&...)
	{}
	template <class... Args>
	void info(Args&&...)
	{}
}
namespace Util::FileHelpers
{
	enum class JsonFileReadResult
	{
		Success,
		NotFound,
		Error
	};
	inline JsonFileReadResult result = JsonFileReadResult::Success;
	inline nlohmann::json defaults = { { "Menu", nlohmann::json::object() }, { "General", nlohmann::json::object() }, { "Advanced", nlohmann::json::object() } };
	inline int reads = 0;
	JsonFileReadResult ReadJsonFile(const std::filesystem::path&, nlohmann::json& value, std::string& error)
	{
		++reads;
		value = defaults;
		if (result == JsonFileReadResult::Error)
			error = "Read failed";
		return result;
	}
}
struct WeatherManager
{
	static inline int refreshes = 0;
	static WeatherManager* GetSingleton()
	{
		static WeatherManager manager;
		return &manager;
	}
	void RefreshFeatureOverrides() { ++refreshes; }
	void NotifyUserSettingsChanged() {}
};
namespace WeatherVariables
{
	struct GlobalWeatherRegistry
	{
		static GlobalWeatherRegistry* GetSingleton()
		{
			static GlobalWeatherRegistry registry;
			return &registry;
		}
		bool HasWeatherSupport(const std::string&) { return false; }
		void CaptureFeatureUserSettings(const std::string&) {}
	};
}
struct SceneSettingsManager
{
	struct BaseSettingsScope
	{
		void Finish() {}
	};
};
namespace Presets
{
	struct LookProfiles
	{
		int loads = 0;
		bool lastLoadFromSavedSettings = true;
		std::function<void()> onLoad;
		static LookProfiles& Get()
		{
			static LookProfiles instance;
			return instance;
		}
		void OnDefaultsRestored() {}
		void Load(const nlohmann::json&, const nlohmann::json&, bool fromSavedSettings = true)
		{
			++loads;
			lastLoadFromSavedSettings = fromSavedSettings;
			if (onLoad)
				onLoad();
		}
		std::string GetLoadError() const { return {}; }
	};
}
namespace MenuUI::PerformancePage
{
	void Save(nlohmann::json& settings) { settings["Performance Profiles"] = { { "retained", true } }; }
	bool rejectAutomatic = false;
	nlohmann::json Apply(std::string_view name)
	{
		return { { "accepted", name == "Automatic" && !rejectAutomatic }, { "error", "Automatic rejected" } };
	}
}
namespace globals
{
	using json = nlohmann::json;
#include "settings_restore_under_test.h"
}
constexpr float kStatsRefreshSeconds = 1;
#include "settings_profiling_enabled_under_test.h"
bool TryGetDisplayGpuMs(const ProfilingRenderer::PerformanceTimingSummary& summary, float& value)
{
	value = summary.gameGpuMs;
	return summary.hasGameGpu;
}
bool TryGetDisplayCpuMs(const ProfilingRenderer::PerformanceTimingSummary& summary, float& value)
{
	value = summary.gameCpuMs;
	return summary.hasGameCpu;
}
#include "settings_footer_under_test.h"
using State = globals::State;
using json = nlohmann::json;
#include "settings_global_actions_under_test.h"
std::vector<Feature*> BuildPerformanceFeatureList() { return {}; }
std::vector<std::string> BuildPerformanceFeaturePrefixes(const std::vector<Feature*>& features)
{
	std::vector<std::string> prefixes;
	for (auto* feature : features)
		prefixes.push_back(feature->GetShortName());
	return prefixes;
}
namespace MenuUI::PerformancePage
{
	void DrawSaveChoice(Feature*, float) {}
	Feature* EditedFeature() { return nullptr; }
}
#include "settings_performance_counters_under_test.h"
#include "settings_stabilizer_navigation_under_test.h"
struct Upscaling
{
	struct Settings
	{
		bool neuralRenderingEnabled = false;
		uint32_t neuralRenderingMode = static_cast<uint32_t>(NeuralRendering::RenderingMode::ReducedResolution);
		uint32_t neuralRenderingModelResolutionPercent = 100;
		bool neuralRenderingGuidedReconstruction = true;
		uint32_t neuralRenderingConfidenceRejectionPercent = 0;
		NeuralRendering::ReconstructionTuning neuralReconstructionTuning{};
		unsigned neuralRenderingPeripheralCompressionPercent = 0;
		unsigned neuralRenderingFaceDetailProtectionPercent = 0;
		bool neuralRenderingPauseInCombat = false;
		bool neuralRenderingPressureResolutionEnabled = true;
		bool neuralCharacterPackedCrops = false;
		bool neuralCharacterRenderingEnabled = false;
		uint32_t neuralCharacterCropMode = 1;
		uint32_t neuralRenderingCentralAreaPercent = 100, neuralRenderingCentralFeatherPixels = 64;
	};
};
namespace NeuralRendering
{
	struct Renderer
	{
		struct Snapshot
		{
			bool outputCommitted = false;
			unsigned effectiveModelResolutionPercent = 100;
		};
		static Renderer& Instance()
		{
			static Renderer renderer;
			return renderer;
		}
		Snapshot GetSnapshot() const { return {}; }
	};
}
#include "Features/VR/RenderDocFrameCapture.h"
#include "settings_model_resolution_under_test.h"
struct RenderDoc
{
	RenderDocFrameCapture vrFrameCapture;
	bool enableRenderDocCapture = false;
	uint32_t captureFrameCount = 1;
	static constexpr uint32_t kMinCaptureFrameCount = 1, kMaxCaptureFrameCount = 120;
	void LoadSettings(nlohmann::json& value);
	void SetCaptureEnabled(bool enabled);
	void DrawSettingsEnabledControl();
	void RestoreDefaultSettings();
	uint32_t GetCaptureFrameCount() const;
	void SetCaptureFrameCount(uint32_t count);
};
using json = nlohmann::json;
#include "settings_renderdoc_frames_under_test.h"
#include "settings_renderdoc_under_test.h"

struct VolumetricLighting : Feature
{
	std::mutex settingsMutex;
	int sanitizations = 0;
	void SanitizeSettings() { ++sanitizations; }
	void DrawSettings();
};
#include "settings_lighting_pages_under_test.h"

struct ShadowControlObservation
{
	ImVec2 center;
	bool disabled;
	float alpha;
	double minimum = 0, maximum = 0;
};
std::map<std::string, ShadowControlObservation> shadowControls;
void ObserveShadowControl(const char* label)
{
	const auto minimum = ImGui::GetItemRectMin();
	shadowControls[label] = { { minimum.x + ImGui::GetFrameHeight() * .5f, minimum.y + ImGui::GetFrameHeight() * .5f },
		(GImGui->LastItemData.ItemFlags & ImGuiItemFlags_Disabled) != 0, ImGui::GetStyle().Alpha };
}
bool TrackedShadowCheckbox(const char* label, bool* value)
{
	const bool changed = Util::Widgets::Checkbox(label, value);
	ObserveShadowControl(label);
	return changed;
}
bool TrackedShadowSlider(const char* label, float* value, float minimum, float maximum, const char* format, ImGuiSliderFlags flags = 0)
{
	const bool changed = Util::Widgets::SliderFloat(label, value, minimum, maximum, format, flags);
	ObserveShadowControl(label);
	shadowControls.at(label).minimum = minimum;
	shadowControls.at(label).maximum = maximum;
	return changed;
}
bool TrackedShadowScalar(const char* label, ImGuiDataType type, void* value, const double* minimum, const double* maximum, const char* format, ImGuiSliderFlags flags = 0)
{
	const bool changed = Util::Widgets::SliderScalar(label, type, value, minimum, maximum, format, flags);
	ObserveShadowControl(label);
	shadowControls.at(label).minimum = *minimum;
	shadowControls.at(label).maximum = *maximum;
	return changed;
}
bool TrackedShadowInt(const char* label, int* value, int minimum, int maximum)
{
	const bool changed = Util::Widgets::SliderInt(label, value, minimum, maximum);
	ObserveShadowControl(label);
	shadowControls.at(label).minimum = minimum;
	shadowControls.at(label).maximum = maximum;
	return changed;
}
namespace LightLimitFixDetail::ShadowCulling
{
	std::atomic_bool available{ true };
	bool conflict = false;
	std::string failure;
#include "settings_shadow_culling_under_test.h"
}
struct LLFShadowsFixture
{
	using uint = unsigned;
	static constexpr int kContactShadowQualityMax = 2;
	static constexpr int kContactShadowClusterBudgetMin = 0, kContactShadowClusterBudgetMax = 8, kStrictContactShadowBudgetMax = 8, kParticleContactShadowBudgetMax = 4;
	struct
	{
		bool ContactShadowsInteriorsOnly = false, EnableParticleContactShadows = false;
		unsigned ContactShadowQuality = 1, ContactShadowClusterBudget = 4, StrictContactShadowBudget = 4, ParticleContactShadowBudget = 1;
		LightLimitFixDetail::ShadowCulling::Settings ShadowCulling;
	} settings;
	bool contact = true;
	bool IsContactShadowsRequested() const { return contact; }
	void SetContactShadowsEnabled(bool value) { contact = value; }
	void DrawContactShadowSettings(bool a_advanced);
	void Draw()
	{
		struct
		{
			bool Is(const char*) const { return true; }
		} page;
#include "settings_llf_shadows_under_test.h"
	}
};
#include "settings_llf_contact_shadows_under_test.h"

struct GrassOptimizations
{
	GrassPolicy::Settings settings;
	mutable std::mutex settingsMutex;
	std::atomic_uint32_t queueSettings{ 3 };
	struct Renderer
	{
		bool IsRenderingAvailable() const { return true; }
	} rendererStorage;
	Renderer* renderer = &rendererStorage;
	GrassPolicy::Settings GetSettings() const;
	bool SetSettings(const GrassPolicy::Settings&, std::string&);
	void DrawControls(bool, std::string_view);
};
struct GrassSliderObservation
{
	ImVec2 start, finish, number;
	float minimum, maximum;
};
std::map<std::string, GrassSliderObservation> grassSliders;
bool TrackedGrassSlider(const char* label, float* value, float minimum, float maximum, const char* format, ImGuiSliderFlags flags = 0)
{
	const bool changed = Util::Widgets::SliderFloat(label, value, minimum, maximum, format, flags);
	const auto number = Util::controls.at(globals::features::vr.headset ? "Click to open the number pad." : "Double-click to enter a value.");
	grassSliders[label] = { { ImGui::GetItemRectMin().x + 2, number.GetCenter().y },
		{ number.Min.x - ImGui::GetStyle().ItemInnerSpacing.x - 2, number.GetCenter().y }, number.GetCenter(), minimum, maximum };
	return changed;
}
#include "settings_grass_under_test.h"

using uint = unsigned int;
struct float3
{
	float x, y, z;
};
using float4 = ImVec4;
namespace REL::Module
{
	bool IsVR() { return globals::features::vr.headset; }
}
bool pbrAvailable = true;
bool IsTruePBRActive() { return pbrAvailable; }
void DrawTruePBRDependentTooltip(bool, const char*) {}
#pragma warning(push)
#pragma warning(disable: 4324)
struct FoliageLighting : Feature
{
#include "settings_foliage_fields_under_test.h"
	Settings settings;
	static constexpr float kAmbientAmountMin = 0, kAmbientAmountMax = 1;
	bool enabled = true;
	bool IsEnabled() const { return enabled; }
	void SanitizeSettings(Settings&) {}
	void DrawFoliageScatteringSetting();
	void DrawFoliageAmbientBoostSetting(bool);
	void DrawFoliageAmbientFlipSetting();
	void DrawGrassScatteringSetting();
	void DrawSettings();
};
#pragma warning(pop)
#include "settings_foliage_under_test.h"
constexpr float kHumanSkinControlMin = 0, kHumanSkinControlMax = 2;
#include "settings_skin_controls_under_test.h"
struct SubsurfaceScattering : Feature
{
#include "settings_skin_fields_under_test.h"
	bool updateKernels = true;
	void DrawSettings();
};
#include "Utils/StringUtils.h"
#include "settings_skin_under_test.h"
namespace AdvancedSkinFixture
{
	struct Skin
	{
#include "settings_advanced_skin_fields_under_test.h"
		bool wetnessActive = true;
		int reloads = 0;
		bool IsWetnessEnabled() const { return wetnessActive; }
		void ReloadTextures() { ++reloads; }
		void DrawSettings();
		void LoadSettings(json&);
		void SaveSettings(json&);
		void RestoreDefaultSettings();
		json CapturePerformanceSettingsState() const;
		void RestorePerformanceToggleState(const json&);
	};
#include "settings_advanced_skin_metadata_under_test.h"
#include "settings_advanced_skin_save_under_test.h"
#include "settings_advanced_skin_under_test.h"
}
#include "settings_ui_inventory_under_test.h"
namespace
{
	bool shellSucceeds = true;
	DWORD shellError = ERROR_SUCCESS;
	INT_PTR shellResult = 33;
	int shellCalls = 0;
	std::wstring shellTarget;
	HINSTANCE FakeShellExecuteW(HWND, LPCWSTR, LPCWSTR target, LPCWSTR, LPCWSTR, int)
	{
		++shellCalls;
		shellTarget = target;
		return reinterpret_cast<HINSTANCE>(shellResult);
	}
	ULONG shellMask = 0;
	bool shellRequestValid = false;
	HRESULT shellComResult = S_OK;
	int shellComInitializations = 0, shellComReleases = 0;
	DWORD shellComFlags = 0;
	std::function<void()> shellOnLaunch;
	HRESULT FakeCoInitializeEx(LPVOID, DWORD flags)
	{
		++shellComInitializations;
		shellComFlags = flags;
		return shellComResult;
	}
	void FakeCoUninitialize() { ++shellComReleases; }
	BOOL FakeShellExecuteExW(SHELLEXECUTEINFOW* request)
	{
		if (shellOnLaunch)
			shellOnLaunch();
		++shellCalls;
		shellTarget = request->lpFile;
		shellMask = request->fMask;
		shellRequestValid = request->cbSize == sizeof(*request) && std::wstring_view(request->lpVerb) == L"open" &&
		                    request->lpParameters == nullptr && request->lpDirectory == nullptr && request->nShow == SW_SHOWNORMAL;
		SetLastError(shellError);
		return shellSucceeds;
	}
}
#define CoInitializeEx FakeCoInitializeEx
#define CoUninitialize FakeCoUninitialize
#define ShellExecuteExW FakeShellExecuteExW
#define ShellExecuteW FakeShellExecuteW
namespace Util
{
#include "settings_shell_under_test.h"
}
#undef ShellExecuteExW
#undef ShellExecuteW
#undef CoUninitialize
#undef CoInitializeEx
#include "settings_capture_feedback_under_test.h"
namespace fmt
{
	using std::format;
}
namespace ThemeManager::Constants
{
	constexpr float POPUP_BUTTON_WIDTH = 100;
}
namespace FeatureConstraints
{
	struct SettingId
	{
		std::string featureShortName, settingPath;
	};
	struct Source
	{
		std::string featureName, featureShortName, reason;
	};
	struct ConstraintResult
	{
		std::vector<Source> sources;
		bool forcedValue;
	};
	std::string FormatConstraintValue(bool value) { return value ? "true" : "false"; }
}
bool g_reactiveWarningShow = false, g_dontShowAgainCheckbox = false;
std::vector<std::pair<FeatureConstraints::SettingId, FeatureConstraints::ConstraintResult>> g_reactiveWarningConstraints;
struct FeatureListRenderer
{
	static void RenderPerformancePage(const char* page, const std::function<void()>& draw, const char* section = nullptr);
	static std::string GetBuiltInPageMenuEntryId(const std::string& page)
	{
		return page == "PerformancePresets" ? "builtin:Performance Presets" : (page == "PerformanceOverlay" || page == "TextureStreaming") ? "" :
		                                                                  page == "PerformanceTuning"                                      ? "builtin:Performance Tuning" :
		                                                                                                                                     "builtin:" + page;
	}
	struct DrawMenuVisitor
	{
		std::string pendingFeatureSelection;
		void RenderReactiveConstraintWarningDialog();
	};
};
bool TrackedSelectable(const char* label)
{
	const bool clicked = ImGui::Selectable(label);
	Util::controls[label] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
	return clicked;
}
#include "settings_constraint_warning_under_test.h"
#include "settings_performance_navigation_under_test.h"

std::map<std::string, ImVec4> presetButtonColors;
ImGuiID presetNameInputId = 0;
bool TrackedPresetNameInput(const char* label, const char* hint, std::string* name)
{
	const bool changed = ImGui::InputTextWithHint(label, hint, name);
	if (std::strcmp(label, "##PresetName") == 0) {
		presetNameInputId = ImGui::GetItemID();
		Util::controls["Preset name input"] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
	}
	return changed;
}
bool TrackedPresetButton(const char* label, ImVec2 size = {})
{
	presetButtonColors[label] = ImGui::GetStyleColorVec4(ImGuiCol_Button);
	const bool clicked = ImGui::Button(label, size);
	Util::controls[label] = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
	return clicked;
}
#include "settings_adaptive_presets_under_test.h"

namespace Util::PathHelpers
{
	std::filesystem::path presetTestRoot;
	int logPathReads = 0;
	std::filesystem::path GetLogPath()
	{
		++logPathReads;
		return {};
	}
	std::filesystem::path GetCommunityShaderPath() { return presetTestRoot; }
	std::filesystem::path GetOverridesPath() { return presetTestRoot / "Overrides"; }
}
namespace RecordingFilesFixture
{
	using namespace MenuUI;
	using Json = nlohmann::json;
	struct Session
	{
		std::string error;
		ActionFeedback openFeedback;
		Util::ShellOpenRequest openRequest;
		std::string previousPath, previousReport;
	};
#include "settings_recording_files_under_test.h"
}
#include "settings_results_under_test.h"

void require(bool condition, const char* reason)
{
	if (!condition)
		throw std::runtime_error(reason);
}
std::string FinishShellRequest(Util::ShellOpenRequest& request)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (std::chrono::steady_clock::now() < deadline) {
		if (auto result = request.Poll())
			return *result;
		std::this_thread::yield();
	}
	throw std::runtime_error("Desktop request did not complete");
}
void FinishShellFeedback(Util::ShellOpenRequest& request, MenuUI::ActionFeedback& feedback)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	do {
		feedback.UpdateShellOpen(request);
		if (!request.Pending())
			return;
		std::this_thread::yield();
	} while (std::chrono::steady_clock::now() < deadline);
	throw std::runtime_error("Desktop feedback did not complete");
}
void frame(const std::function<void()>& draw)
{
	// The headless legacy backend must rebuild after a new font size is baked.
	if (!ImGui::GetIO().Fonts->IsBuilt()) {
		unsigned char* pixels;
		int width, height;
		ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
		ImGui::GetIO().Fonts->SetTexID(ImTextureID(1));
	}
	ImGui::NewFrame();
	ImGui::SetNextWindowPos({ 0, 0 });
	ImGui::SetNextWindowSize({ 900, 700 });
	ImGui::Begin("Test", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
	draw();
	ImGui::End();
	ImGui::Render();
	require(GImGui->ErrorCountCurrentFrame == 0, "UI frame leaves ImGui windows, IDs and styles balanced");
}
int VisibleTextIndices(const ImRect& bounds)
{
	int count = 0;
	const auto white = ImGui::GetIO().Fonts->TexUvWhitePixel;
	for (const auto* list : ImGui::GetDrawData()->CmdLists) {
		for (const auto& command : list->CmdBuffer) {
			const ImRect clip({ command.ClipRect.x, command.ClipRect.y }, { command.ClipRect.z, command.ClipRect.w });
			for (unsigned int i = 0; i < command.ElemCount; ++i) {
				const auto& vertex = list->VtxBuffer[command.VtxOffset + list->IdxBuffer[command.IdxOffset + i]];
				if ((vertex.col & IM_COL32_A_MASK) && (vertex.uv.x != white.x || vertex.uv.y != white.y) && bounds.Contains(vertex.pos) && clip.Contains(vertex.pos))
					++count;
			}
		}
	}
	return count;
}
void click(const ImVec2& point, const std::function<void()>& draw, int mouseButton = 0)
{
	auto& io = ImGui::GetIO();
	io.AddMousePosEvent(point.x, point.y);
	frame(draw);
	io.AddMouseButtonEvent(mouseButton, true);
	frame(draw);
	io.AddMouseButtonEvent(mouseButton, false);
	frame(draw);
}
void key(ImGuiKey keyCode, const std::function<void()>& draw)
{
	auto& io = ImGui::GetIO();
	io.AddKeyEvent(keyCode, true);
	frame(draw);
	io.AddKeyEvent(keyCode, false);
	frame(draw);
}
#include "feature_settings_save_test.h"
#include "ui_preferences_test.h"

#include "profiler_recording_ui_test.h"
#include "settings_performance_preview_under_test.h"

int main()
{
	try {
		{
			using MenuUI::SurfaceOpacity;
			const auto defaults = json::object().get<SurfaceOpacity>();
			require(SurfaceOpacity::Resolve(defaults.Header, 0) == 0 &&
						SurfaceOpacity::Resolve(defaults.Background, .4f) == .4f &&
						SurfaceOpacity::Resolve(defaults.Content, .4f) == .4f,
				"old themes preserve each background layer's appearance");
			auto opacity = defaults;
			require(opacity.Apply({ { "Header", .75 }, { "Background", 0 }, { "Content", 1 } }), "accept independent transparency endpoints");
			const json saved = opacity;
			require(json(saved.get<SurfaceOpacity>()) == saved, "surface opacity survives a theme round trip");
			require(opacity.Apply({ { "Header", -1 } }) && opacity.Background == 0 && opacity.Content == 1,
				"partial resets preserve the other layers");
			const json before = opacity;
			for (const json invalid : { json{ { "Header", .5 }, { "Content", 2 } }, json{ { "Header", -.5 } },
					 json{ { "Header", "0.5" } }, json{ { "Unknown", 0 } }, json{ { "Header", nullptr } },
					 json{ { "Header", std::numeric_limits<double>::quiet_NaN() } },
					 json{ { "Content", std::numeric_limits<double>::infinity() } }, json::array() }) {
				require(!opacity.Apply(invalid) && json(opacity) == before, "invalid opacity patches leave every layer unchanged");
				bool rejected = false;
				try {
					(void)invalid.get<SurfaceOpacity>();
				} catch (const std::invalid_argument&) {
					rejected = true;
				}
				require(rejected, "invalid theme opacity is rejected before publication");
			}
			require(SurfaceOpacity::Resolve(std::numeric_limits<float>::quiet_NaN(), .4f) == .4f &&
						SurfaceOpacity::Resolve(2, 0) == 1 && SurfaceOpacity::Resolve(-1, -2) == 0,
				"draw-time opacity stays finite and bounded");
		}
		{
			using Action = MenuUI::GlobalSettingsAction;
			const std::string defaultHelp = MenuUI::GetGlobalSettingsActionHelp(Action::Save);
			for (const bool success : { false, true }) {
				globals::menu->ReportSettingsSaveResult(success, "Settings save result: preserve 100% of the user's values.");
				require(MenuUI::GetGlobalSettingsActionHelp(Action::Save) == globals::menuStorage.message.c_str(),
					"save feedback borrows persistent menu storage instead of a temporary string");
			}
			globals::menu->ClearSettingsSaveResult();
			require(MenuUI::GetGlobalSettingsActionHelp(Action::Save) == defaultHelp, "cleared feedback restores the save action help");
		}
		FeatureSettingsSaveTest::Run(require);
		FeatureSettingsSaveTest::RunStartup(require);
		UIPreferencesTest::Run(require);
		{
			RenderDoc capture;
			auto& state = globals::stateStorage;
			capture.SetCaptureEnabled(true);
			capture.SetCaptureEnabled(true);
			require(state.frameAnnotations && !state.useFrameAnnotations, "repeated capture enable preserves the annotation baseline");
			capture.vrFrameCapture.Queue(3);
			capture.RestoreDefaultSettings();
			require(capture.vrFrameCapture.Pending() == 0, "disabling capture cancels queued stereo captures");
			require(!capture.enableRenderDocCapture && !state.frameAnnotations && capture.GetCaptureFrameCount() == 1, "capture defaults restore the pre-capture annotation setting");
			for (const bool annotations : { false, true }) {
				capture.SetCaptureEnabled(true);
				json advanced{ { "Frame Annotations", annotations } };
				state.LoadFrameAnnotations(advanced);
				json settings{ { "Enable RenderDoc Capture", false }, { "Capture Frame Count", 200 } };
				capture.LoadSettings(settings);
				require(!capture.enableRenderDocCapture && state.frameAnnotations == annotations && capture.GetCaptureFrameCount() == 120, "loading capture Off respects the loaded annotation preference and frame-count bounds");
				settings["Enable RenderDoc Capture"] = true;
				capture.LoadSettings(settings);
				capture.RestoreDefaultSettings();
				require(state.frameAnnotations == annotations, "loaded capture enable restores the loaded annotation preference when reset");
			}
			state.frameAnnotations = state.useFrameAnnotations = false;
		}
		using MenuUI::ParseNumber;
		{
			json saved = { { "Skylighting", { { "quality", 1 } } },
				{ "Performance Selection", { { "profile", "Automatic" }, { "features", { { "Skylighting", "Automatic" }, { "Wetterness", "Quality" } } } } } };
			const json current = { { "Skylighting", { { "quality", 2 } } },
				{ "Performance Selection", { { "profile", "Performance" }, { "features", { { "Skylighting", "" }, { "Wetterness", "Performance" } } } } } };
			require(!FeatureSettingsScope::MenuSettingsEqual(saved, current, "Skylighting"), "deselection alone marks feature metadata dirty");
			FeatureSettingsScope::Copy(saved, current, "Skylighting");
			require(saved["Skylighting"]["quality"] == 2 && saved["Performance Selection"]["profile"] == "Automatic" &&
						saved["Performance Selection"]["features"]["Wetterness"] == "Quality" &&
						FeatureSettingsScope::MenuSettingsEqual(saved, current, "Skylighting"),
				"a feature save owns its explicit deselection and settings, preserving other preset selections");
			FeatureSettingsScope::Copy(saved, json::object(), "Skylighting");
			require(!FeatureSettingsScope::PresetSelection(saved, "Skylighting") && saved["Performance Selection"]["features"]["Wetterness"] == "Quality",
				"legacy feature saves clear only their own stale selection metadata");
		}
		{
			json legacy{ { "CS Editor", { { "legacy", true } } }, { "Untouched", 42 } };
			require(SettingsMigrations::MigrateEditorSettingsRootLayer(legacy) && legacy["CSX Editor"]["legacy"] == true && !legacy.contains("CS Editor") && legacy["Untouched"] == 42,
				"legacy editor settings move to the CSX Editor name without changing other features");
			require(!SettingsMigrations::MigrateEditorSettingsRootLayer(legacy), "editor settings migration is idempotent");
			json explicitCurrent{ { "CS Editor", { { "legacy", true } } }, { "CSX Editor", nullptr } };
			SettingsMigrations::MigrateEditorSettingsRootLayer(explicitCurrent);
			require(explicitCurrent["CSX Editor"].is_null() && !explicitCurrent.contains("CS Editor"), "explicit current editor settings take precedence, including null");
			json defaults{ { "CSX Editor", nullptr } };
			json user{ { "CS Editor", { { "fromUser", true } } } };
			SettingsMigrations::MigrateEditorSettingsRootLayer(user);
			defaults.merge_patch(user);
			require(defaults["CSX Editor"]["fromUser"] == true, "legacy user settings override current defaults after layer migration");
			json scoped{ { "CS Editor", nullptr }, { "Untouched", 42 } };
			const json saved{ { "CS Editor", { { "legacy", true } } } };
			FeatureSettingsScope::Copy(scoped, saved, "CSX Editor");
			require(scoped["CSX Editor"]["legacy"] == true && !scoped.contains("CS Editor") && scoped["Untouched"] == 42,
				"scoped editor settings accept legacy presets and write only the canonical name");
			json globalOverride{ { "VR", { { "value", 1 } } }, { "Reverse Z", { { "EnableReverseZBuffer", false } } },
				{ "Disable at Boot", { { "ReverseZ", true }, { "Other", true } } }, { "Untouched", 42 } };
			const json currentVR{ { "VR", { { "value", 2 } } }, { "Reverse Z", { { "EnableReverseZBuffer", true } } } };
			FeatureSettingsScope::Copy(globalOverride, currentVR, "VR");
			require(globalOverride["VR"]["value"] == 2 && globalOverride["Reverse Z"]["EnableReverseZBuffer"] == true &&
						!globalOverride["Disable at Boot"].contains("ReverseZ") && globalOverride["Disable at Boot"]["Other"] == true && globalOverride["Untouched"] == 42,
				"VR override scope includes Reverse Z and clears only its obsolete startup gate");
		}
		require(ParseNumber<float>("0.25", 0, 1) == .25f, "fraction parsing");
		require(ParseNumber<int>("-2", -5, 5) == -2, "signed parsing");
		for (const char* invalid : { "", " ", "0.2x", "nan", "inf", "1e99", "1.1", "-0.1" })
			require(!ParseNumber<float>(invalid, 0, 1), "invalid float rejected");
		for (const char* invalid : { "1.0", "2147483648", "1x" })
			require(!ParseNumber<int>(invalid, 0, 100), "invalid integer rejected");
		require(!ParseNumber<unsigned>("-1", 0, 100), "unsigned sign rejected");
		require(!ParseNumber<float>("0", std::numeric_limits<float>::quiet_NaN(), 1), "invalid range rejected");
		require(!ParseNumber<float>("0", 1, 0), "reversed range rejected");

		const nlohmann::json savedMenu = {
			{ "AutoHideFeatureList", true }, { "SelectedThemePreset", "NordicFrost" },
			{ "FirstTimeSetupCompleted", true }, { "RequireShiftToDock", false }
		};
		const auto expectedMenu = nlohmann::json(savedMenu.get<Menu::Settings>());
		require(!savedMenu.get<Menu::Settings>().HideOverviewTabs, "existing settings retain Overview by default");
		auto hiddenCounterMenu = savedMenu;
		hiddenCounterMenu["ShowFeaturePerformanceCounters"] = false;
		require(nlohmann::json(hiddenCounterMenu.get<Menu::Settings>()) == expectedMenu,
			"legacy hidden counters are ignored and omitted from saved settings");
		for (const bool hide : { false, true }) {
			auto preferences = savedMenu.get<Menu::Settings>();
			preferences.HideOverviewTabs = hide;
			const nlohmann::json saved = preferences;
			require(saved.at("HideOverviewTabs") == hide && saved.get<Menu::Settings>().HideOverviewTabs == hide,
				"Overview preference round-trips through the real CSX settings serializer");
		}
		for (const float scale : { -1.0f, -0.5f, 0.0f, 0.35f, 1.0f }) {
			auto preferences = savedMenu.get<Menu::Settings>();
			preferences.GlobalScale = scale;
			const nlohmann::json saved = preferences;
			require(saved.at("GlobalScale") == scale && saved.get<Menu::Settings>().GlobalScale == scale,
				"menu zoom survives Save settings and Load saved without saving a theme");
			require(!saved.contains("Theme"), "saving menu zoom does not publish unsaved theme edits");
			auto reopened = saved.get<Menu::Settings>();
			reopened.Theme.GlobalScale = 0.7f;
			RestoreMenuZoom(reopened, saved);
			require(reopened.GlobalScale == scale, "saved menu zoom wins over the selected theme on reload");
			auto legacy = savedMenu.get<Menu::Settings>();
			legacy.Theme.GlobalScale = scale;
			RestoreMenuZoom(legacy, savedMenu);
			require(legacy.GlobalScale == scale, "legacy theme zoom migrates when menu zoom is absent");
		}
		for (const auto* key : { "UI Mode", "PerformanceUiMode" }) {
			for (const auto& obsoleteValue : nlohmann::json::array({ 0, 1, -1, "invalid", nullptr })) {
				auto legacyMenu = savedMenu;
				legacyMenu[key] = obsoleteValue;
				const auto loaded = legacyMenu.get<Menu::Settings>();
				require(nlohmann::json(loaded) == expectedMenu, "legacy mode keys must not hide controls or change other menu preferences");
				require(!nlohmann::json(loaded).contains(key), "saving must retire obsolete mode keys");
			}
		}

		{
			std::string error;
			require(!Util::OpenShellFile({}, error) && !error.empty() && shellCalls == 0 && shellComInitializations == 0,
				"empty shell targets fail without initializing COM or launching");
			const auto target = std::filesystem::temp_directory_path() / L"capture-\u65e5\u672c.html";
			for (const auto& invalid : { std::filesystem::path("relative.html"), std::filesystem::path(target.native() + std::wstring(1, L'\0') + L".html") })
				require(!Util::OpenShellFile(invalid, error) && shellCalls == 0 && shellComInitializations == 0,
					"relative and embedded-null paths cannot reach the shell");
			shellSucceeds = false;
			for (const DWORD failure : { ERROR_FILE_NOT_FOUND, ERROR_ACCESS_DENIED, ERROR_DDE_FAIL, ERROR_NO_ASSOCIATION, ERROR_CANCELLED }) {
				shellError = failure;
				require(!Util::OpenShellFile(target, error) && error.find(Util::PathToUtf8(target)) != error.npos &&
							error.find(std::format("Windows error {}", failure)) != error.npos,
					"Windows launch failure codes remain visible with Unicode paths");
			}
			shellSucceeds = true;
			require(Util::OpenShellFile(target, error) && error.empty() && shellTarget == target.native(), "successful shell launch preserves the target and clears stale errors");
			require(shellRequestValid && (shellMask & SEE_MASK_NOASYNC) && (shellMask & SEE_MASK_FLAG_NO_UI) && !(shellMask & SEE_MASK_ASYNCOK),
				"document launches finish their handoff without a message pump or hidden Windows error dialog");
			require(shellComFlags == (COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) && shellComReleases == shellComInitializations,
				"shell calls initialize COM and balance it after both success and failure");
			const auto callsBeforeComFailure = shellCalls;
			const auto releasesBeforeComFailure = shellComReleases;
			shellComResult = E_OUTOFMEMORY;
			require(!Util::OpenShellFile(target, error) && error.find("COM error") != error.npos && shellCalls == callsBeforeComFailure && shellComReleases == releasesBeforeComFailure,
				"COM initialization failure reports the cause without launching or uninitializing");
			shellComResult = RPC_E_CHANGED_MODE;
			require(!Util::OpenShellFile(target, error) && shellCalls == callsBeforeComFailure && shellComReleases == releasesBeforeComFailure,
				"an incompatible COM apartment cannot reach apartment-threaded shell handlers");
			shellComResult = S_FALSE;
			require(Util::OpenShellFile(target, error) && shellComReleases == releasesBeforeComFailure + 1,
				"an existing matching COM apartment balances the successful initialization reference");
			shellComResult = S_OK;
			{
				std::promise<void> entered, release;
				auto launched = entered.get_future();
				auto resume = release.get_future().share();
				const auto owner = std::this_thread::get_id();
				std::thread::id shellThread;
				shellOnLaunch = [&] {
					shellThread = std::this_thread::get_id();
					entered.set_value();
					if (resume.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
						throw std::runtime_error("Mock shell was not released");
				};
				Util::ShellOpenRequest request;
				require(!request.Start({}, error) && !request.Pending(), "invalid async targets fail before creating a worker");
				auto copiedTarget = target;
				require(request.Start(copiedTarget, error) && error.empty() && request.Pending(), "desktop launch queues without waiting for the shell");
				copiedTarget.clear();
				require(launched.wait_for(std::chrono::seconds(5)) == std::future_status::ready && shellThread != owner,
					"shell handoff runs off the calling thread");
				require(!request.Poll() && !request.Start(target, error), "pending shell work neither blocks polling nor accepts a duplicate");
				MenuUI::ActionFeedback feedback;
				feedback.UpdateShellOpen(request);
				require(!feedback.error && feedback.message == "Opening on the desktop...", "pending feedback cannot claim launch completion");
				release.set_value();
				FinishShellFeedback(request, feedback);
				require(!feedback.error && shellTarget == target.native() && !request.Poll(), "the worker owns the path and completion is consumed once");
				const auto completedMessage = feedback.message;
				feedback.UpdateShellOpen(request);
				require(feedback.message == completedMessage, "completion feedback persists across frames");
				shellOnLaunch = [] { throw std::runtime_error("Shell extension failed"); };
				require(request.Start(target, error), "a completed request can be replaced");
				require(FinishShellRequest(request).find("Shell extension failed") != std::string::npos, "worker exceptions become visible failures");
				shellOnLaunch = {};
				const auto callsBeforeFolderFailure = shellCalls;
				require(request.Start(std::filesystem::absolute(__FILE__) / "folder", error, true), "folder creation is queued on the worker");
				require(!FinishShellRequest(request).empty() && shellCalls == callsBeforeFolderFailure, "folder creation failure is reported before calling the shell");
			}
			const auto initializationsBeforeLink = shellComInitializations;
			const auto callsBeforeEmpty = shellCalls;
			require(!Util::OpenInShell({}, error) && !error.empty() && shellCalls == callsBeforeEmpty, "legacy empty targets fail without launching");
			for (const INT_PTR failure : { 0, 2, 5, 31, 32 }) {
				shellResult = failure;
				require(!Util::OpenInShell(target, error) && error.find(Util::PathToUtf8(target)) != error.npos, "legacy shell failure codes retain their Unicode target");
			}
			shellResult = 33;
			require(Util::OpenInShell("https://example.com/", error) && shellComInitializations == initializationsBeforeLink,
				"legacy web-link callers retain their existing shell contract");
			{
				using namespace RecordingFilesFixture;
				const auto folder = std::filesystem::temp_directory_path() / L"CSX reports \u65e5\u672c";
				const auto journal = folder / "recording.jsonl", html = folder / "recording.html";
				Json status{ { "path", Util::PathToUtf8(journal) }, { "reportState", "ready" }, { "htmlReport", Util::PathToUtf8(html) } };
				Session session;
				require(OpenRecordingFile(status, session, false).empty() && FinishShellRequest(session.openRequest).empty() && shellTarget == folder.native(), "folder action uses the saved recording location");
				require(OpenRecordingFile(status, session, true).empty() && FinishShellRequest(session.openRequest).empty() && shellTarget == html.native() && Util::PathHelpers::logPathReads == 0,
					"saved report actions work without rediscovering the SKSE folder");
				status["reportState"] = "partial";
				require(OpenRecordingFile(status, session, true).empty() && FinishShellRequest(session.openRequest).empty() && shellTarget == html.native(), "completed parts remain accessible when another HTML part failed");
				status["reportState"] = "generating";
				const auto callsBeforeUnavailable = shellCalls;
				require(!OpenRecordingFile(status, session, true).empty() && shellCalls == callsBeforeUnavailable, "unfinished HTML is not opened");
				session.previousPath = Util::PathToUtf8(journal);
				session.previousReport = Util::PathToUtf8(html);
				status["path"] = "";
				require(OpenRecordingFile(status, session, true).empty() && FinishShellRequest(session.openRequest).empty() && shellTarget == html.native(), "previous completed HTML remains available during finalization");
				require(OpenRecordingFile(status, session, false).empty() && FinishShellRequest(session.openRequest).empty() && shellTarget == folder.native(), "previous recording retains its exact folder");
				shellSucceeds = false;
				shellError = ERROR_ACCESS_DENIED;
				require(OpenRecordingFile(status, session, true).empty() && !FinishShellRequest(session.openRequest).empty(), "shell failures reach recording feedback");
				shellSucceeds = true;
				session = {};
				require(!OpenRecordingFile(status, session, false).empty() && Util::PathHelpers::logPathReads == 1, "missing initial log folder fails visibly");
			}
			const auto accepted = CaptureRequestFeedback({ { "ok", true }, { "result", { { "state", "queued" } } } }, "Requested");
			require(!accepted.error && accepted.message == "Requested", "accepted capture actions show success");
			for (const auto& response : nlohmann::json::array({ { { "ok", false }, { "error", { { "message", "Capture is busy" } } } },
					 { { "ok", true }, { "result", { { "state", "failed_partial" }, { "error", "Disk is full" } } } },
					 { { "ok", false }, { "error", { { "code", "transport_error" } } } } })) {
				const auto feedback = CaptureRequestFeedback(response, "Requested");
				require(feedback.error && !feedback.message.empty() && feedback.message != "Requested", "capture rejection, partial failure and transport failures cannot appear as success");
			}
		}

		ImGui::CreateContext();
		GImGui->ErrorCallback = [](ImGuiContext*, void*, const char* message) { throw std::runtime_error(message); };
		auto& io = ImGui::GetIO();
		io.DisplaySize = { 1000, 800 };
		io.DeltaTime = 1.0f / 60;
		io.IniFilename = nullptr;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		unsigned char* pixels;
		int width, height;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
		io.Fonts->SetTexID(ImTextureID(1));

		for (float zoom : { .5f, 1.0f, 1.5f, 2.0f }) {
			ImGui::GetStyle().FontScaleMain = zoom;
			frame([&] {
				const float base = ImGui::GetFontSize();
				{
					Util::Widgets::ControlStyle controls(true);
					require(std::abs(ImGui::GetFontSize() - base * (14.0f / 12.0f)) < 1.1f,
						"slider labels apply global zoom exactly once");
				}
				require(ImGui::GetFontSize() == base, "slider typography restores font state");
			});
		}
		ImGui::GetStyle().FontScaleMain = 1;
		TestProfilerRecordingControls();

		{
			using namespace RecordingFilesFixture;
			const auto folder = std::filesystem::temp_directory_path() / L"CSX reports \u65e5\u672c";
			const auto html = folder / "recording.html";
			Json status{ { "path", Util::PathToUtf8(folder / "recording.jsonl") }, { "reportState", "ready" }, { "htmlReport", Util::PathToUtf8(html) } };
			Session session;
			session.error = "Previous recording failed";
			float panelWidth = 650;
			float contentWidth = 0, labelBoundaryWidth = 0;
			ImRect folderButton, reportButton;
			const auto draw = [&] {
				ImGui::BeginChild("RecordingFiles", { panelWidth, 350 });
				{
					MenuUI::PageNoticeScope notices;
					notices.Reserve();
					contentWidth = ImGui::GetContentRegionAvail().x;
					labelBoundaryWidth = ImGui::CalcTextSize("Open folder").x +
					                     (ImGui::CalcTextSize("Open session HTML").x + ImGui::CalcTextSize("Open previous HTML").x) * .5f +
					                     ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x;
					DrawRecordingFiles(status, session);
					for (const auto& [help, bounds] : Util::controls) {
						if (help.starts_with("Opens the recordings folder"))
							folderButton = bounds;
						if (help.starts_with("Opens the latest completed stutter report"))
							reportButton = bounds;
					}
				}
				ImGui::EndChild();
			};
			const auto initialCalls = shellCalls;
			for (const float zoom : { 1.0f, 1.8f }) {
				ImGui::GetStyle().FontScaleMain = zoom;
				for (const bool narrow : { false, true }) {
					panelWidth = narrow ? 180 * zoom : 650;
					frame(draw);
					frame(draw);
					require(narrow ? reportButton.Min.y > folderButton.Max.y : reportButton.Min.y == folderButton.Min.y,
						"recording file buttons stack only when their visible labels do not fit");
				}
			}
			require(shellCalls == initialCalls, "drawing recording file controls never launches a shell action");
			ImGui::GetStyle().FontScaleMain = 1;
			panelWidth = 650;
			frame(draw);
			click(folderButton.GetCenter(), draw);
			FinishShellFeedback(session.openRequest, session.openFeedback);
			frame(draw);
			require(shellCalls == initialCalls + 1 && shellTarget == folder.native() && !session.openFeedback.error && !session.openFeedback.message.empty(),
				"folder click launches once and retains desktop feedback");
			require(session.error == "Previous recording failed", "opening a folder must not erase a recording failure");
			shellSucceeds = false;
			shellError = ERROR_ACCESS_DENIED;
			click(reportButton.GetCenter(), draw);
			FinishShellFeedback(session.openRequest, session.openFeedback);
			frame(draw);
			require(shellCalls == initialCalls + 2 && session.openFeedback.error && session.openFeedback.message.find("Windows error 5") != std::string::npos,
				"report shell failure remains visible after the click frame");
			require(session.error == "Previous recording failed", "shell failures must not replace recording failures");
			shellSucceeds = true;
			status["reportState"] = "generating";
			session.previousReport = Util::PathToUtf8(folder / "previous.html");
			panelWidth = labelBoundaryWidth + panelWidth - contentWidth;
			frame(draw);
			frame(draw);
			const auto reportPosition = reportButton.Min;
			io.AddMousePosEvent(reportButton.GetCenter().x, reportButton.GetCenter().y);
			frame(draw);
			io.AddMouseButtonEvent(0, true);
			frame(draw);
			status["reportState"] = "ready";
			io.AddMouseButtonEvent(0, false);
			frame(draw);
			FinishShellFeedback(session.openRequest, session.openFeedback);
			require(shellCalls == initialCalls + 3 && shellTarget == html.native() && !session.openFeedback.error,
				"report completion during a click preserves the action and opens the finalized report");
			require(reportButton.Min.x == reportPosition.x && reportButton.Min.y == reportPosition.y,
				"report completion must not move a pressed button across the wrapping boundary");
			status["reportState"] = "generating";
			session.previousReport.clear();
			frame(draw);
			click(reportButton.GetCenter(), draw);
			require(shellCalls == initialCalls + 3, "HTML stays disabled until a finalized report is available");
		}

		{
			const auto folder = std::filesystem::temp_directory_path() / L"CSX tuning \u65e5\u672c";
			const auto report = folder / "session.html";
			std::filesystem::path selectedReport;
			std::promise<void> entered, release;
			auto launched = entered.get_future();
			auto resume = release.get_future().share();
			Util::ShellOpenRequest request;
			MenuUI::ActionFeedback feedback;
			ImRect folderButton, reportButton;
			const auto draw = [&] {
				MenuUI::PageNoticeScope notices;
				notices.Reserve();
				feedback.UpdateShellOpen(request);
				MenuUI::PerformanceResultsPage::DrawOpenFileButton("Open folder", [&] { return folder; }, request, feedback);
				folderButton = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				MenuUI::PerformanceResultsPage::DrawOpenFileButton("Open session HTML", [&] { return selectedReport; }, request, feedback, selectedReport.empty());
				reportButton = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				feedback.UpdateShellOpen(request);
				feedback.Draw();
			};
			const auto initialCalls = shellCalls;
			frame(draw);
			click(reportButton.GetCenter(), draw);
			require(shellCalls == initialCalls && !request.Pending(), "tuning HTML cannot open without a saved report");
			selectedReport = report;
			shellOnLaunch = [&] {
				entered.set_value();
				if (resume.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
					throw std::runtime_error("Mock tuning shell was not released");
			};
			click(reportButton.GetCenter(), draw);
			require(launched.wait_for(std::chrono::seconds(5)) == std::future_status::ready && request.Pending(), "tuning HTML click queues a worker");
			click(folderButton.GetCenter(), draw);
			require(request.Pending() && !feedback.error, "tuning disables other open buttons while the shell is pending");
			release.set_value();
			FinishShellFeedback(request, feedback);
			require(shellCalls == initialCalls + 1 && shellTarget == report.native(), "tuning opens the owned Unicode report exactly once");
			shellOnLaunch = {};
			shellSucceeds = false;
			shellError = ERROR_NO_ASSOCIATION;
			frame(draw);
			click(folderButton.GetCenter(), draw);
			FinishShellFeedback(request, feedback);
			frame(draw);
			require(feedback.error && feedback.message.find(std::format("Windows error {}", ERROR_NO_ASSOCIATION)) != std::string::npos &&
						shellTarget == folder.native() && shellCalls == initialCalls + 2,
				"tuning folder errors remain visible after the click frame");
			shellSucceeds = true;
		}

		{
			float panelWidth = 840, fontSize = 13, scrollOffset = 0;
			int visiblePanels = 0;
			const auto drawPanels = [&] {
				visiblePanels = 0;
				ImGui::PushFont(ImGui::GetFont(), fontSize);
				ImGui::SetNextWindowScroll({ 0, scrollOffset });
				ImGui::BeginChild("ScrollingHeadings", { panelWidth, 350 });
				{
					MenuUI::DetailGrid grid("HeadingProfiles", 2, ImGui::GetFontSize() * 32);
					for (int heading = 0; heading < 12; ++heading) {
						grid.Next();
						auto* window = ImGui::GetCurrentWindow();
						auto* draw = ImGui::GetWindowDrawList();
						const int firstVertex = draw->VtxBuffer.Size;
						const float workRight = window->WorkRect.Max.x;
						const int groupDepth = GImGui->GroupStack.Size;
						const auto background = MenuUI::SectionPanelStyle::Background();
						require(std::abs(background.w * 2 - MenuUI::SettingsBarColor(ImGuiCol_FrameBg, true).w) < .001f,
							"section surfaces use half the inactive tab opacity");
						const ImU32 color = ImGui::GetColorU32(background);
						ImRect title, control;
						{
							MenuUI::SectionPanelScope panels;
							MenuUI::SectionHeading(heading % 2 ? "Humanoid Skin (Female)" : "Humanoid Skin (Male)");
							title = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
							ImGui::Dummy({ 0, 100 });
							control = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
						}
						require(window->WorkRect.Max.x == workRight && GImGui->GroupStack.Size == groupDepth,
							"section panels restore content width and group state before the next column");
						ImRect surface{ { FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX } };
						for (int index = firstVertex; index < draw->VtxBuffer.Size; ++index)
							if (draw->VtxBuffer[index].col == color)
								surface.Add(draw->VtxBuffer[index].pos);
						require(surface.GetWidth() > 0 && surface.Min.x < title.Min.x && surface.Max.y > control.Max.y,
							"a padded section surface encloses its heading and all following controls");
						if (window->ClipRect.Overlaps(title))
							++visiblePanels;
					}
				}
				ImGui::EndChild();
				ImGui::PopFont();
			};
			for (const float caseWidth : { 360.0f, 840.0f })
				for (const float font : { 13.0f, 22.0f, 32.0f }) {
					panelWidth = caseWidth;
					fontSize = font;
					for (const float offset : { 0.0f, 1.0f, 17.25f, 71.5f, 132.75f, 240.0f }) {
						scrollOffset = offset;
						frame(drawPanels);
						frame(drawPanels);
						require(visiblePanels > 0, "scrolling fixture must exercise visible panels");
					}
				}
		}

		{
			bool panelToggle = false, returnEarly = false;
			ImRect toggleBounds;
			const auto drawPanelControls = [&] {
				auto* window = ImGui::GetCurrentWindow();
				const float workRight = window->WorkRect.Max.x;
				const ImGuiID toggleId = ImGui::GetID("Panel toggle");
				{
					MenuUI::SectionPanelScope panels;
					MenuUI::SectionHeading("Interactive section");
					require(ImGui::GetItemRectSize().y > ImGui::GetTextLineHeight(), "section titles have a stronger type hierarchy than control labels");
					ImGui::Checkbox("Panel toggle", &panelToggle);
					toggleBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
					require(ImGui::GetItemID() == toggleId, "panel decoration preserves control identity");
					{
						MenuUI::SectionPanelScope nested;
						MenuUI::SectionHeading("Related controls");
						ImGui::TextUnformatted("Helper sections form separate flat panels.");
					}
					MenuUI::SectionPanelScope::CloseCurrent();
					MenuUI::DetailGrid columns("PanelBoundaryColumns", 2, 200);
					for (int column = 0; column < 2; ++column) {
						columns.Next();
						MenuUI::SectionHeading(column ? "Second column" : "First column");
						ImGui::TextUnformatted("Column-local controls");
						if (returnEarly)
							return;
					}
				}
				require(window->WorkRect.Max.x == workRight, "panels restore layout after column transitions");
			};
			frame(drawPanelControls);
			frame(drawPanelControls);
			click(toggleBounds.GetCenter(), drawPanelControls);
			require(panelToggle, "controls remain clickable inside their panel padding");
			returnEarly = true;
			frame(drawPanelControls);
		}

		{
			ImRect firstControl, secondControl, tableControl, childControl;
			const auto drawPanelBoundaries = [&] {
				auto* window = ImGui::GetCurrentWindow();
				const auto work = window->WorkRect;
				const int groups = GImGui->GroupStack.Size;
				{
					MenuUI::SectionPanelScope outer;
					MenuUI::SectionHeading("First section");
					ImGui::TextUnformatted("First control");
					firstControl = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
					const auto* draw = ImGui::GetWindowDrawList();
					const int beforeHandoff = draw->VtxBuffer.Size;
					{
						MenuUI::SectionPanelScope helper;
						MenuUI::SectionHeading("Second section");
						require(draw->VtxBuffer[beforeHandoff].pos.y <= firstControl.Min.y,
							"a helper heading finishes the preceding surface before drawing its own heading");
						ImGui::TextUnformatted("Second control");
						secondControl = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
						require(firstControl.Min.x == secondControl.Min.x && secondControl.Min.y > firstControl.Max.y,
							"helper sections remain flat and do not accumulate indentation");
					}
					MenuUI::SectionHeading("Table section");
					if (ImGui::BeginTable("PanelNestedTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
						for (int column = 0; column < 2; ++column) {
							ImGui::TableNextColumn();
							const float left = ImGui::GetCursorScreenPos().x;
							MenuUI::SectionPanelScope cell;
							MenuUI::SectionHeading(column ? "Right" : "Left");
							require(ImGui::GetItemRectMin().x == left, "nested table headings reuse the enclosing surface");
							ImGui::TextUnformatted("Table control");
							tableControl = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
						}
						ImGui::EndTable();
					}
					MenuUI::SectionHeading("Legacy columns");
					ImGui::Columns(2, "PanelLegacyColumns", false);
					ImGui::TextUnformatted("Column one");
					MenuUI::SectionPanelScope::CloseCurrent();
					ImGui::NextColumn();
					ImGui::TextUnformatted("Column two");
					ImGui::Columns(1);
					MenuUI::SectionHeading("Child section");
					ImGui::BeginChild("PanelNestedChild", { 0, 100 });
					{
						MenuUI::SectionPanelScope child;
						MenuUI::SectionHeading("Child controls");
						ImGui::TextUnformatted("Child control");
						childControl = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
						MenuUI::SectionPanelScope::CloseCurrent();
						ImGui::EndChild();
					}
				}
				require(window->WorkRect.Min.x == work.Min.x && window->WorkRect.Max.x == work.Max.x && GImGui->GroupStack.Size == groups,
					"table, legacy columns, helper and child boundaries restore the owning layout");
			};
			frame(drawPanelBoundaries);
			frame(drawPanelBoundaries);
			for (const auto& bounds : { firstControl, secondControl, tableControl, childControl })
				require(VisibleTextIndices(bounds) > 0, "panel draw-channel merging retains controls in every layout");
		}
		{
			bool checkAllocations = false;
			const auto drawRepeatedPanels = [&] {
				const auto allocations = GImGui->DebugAllocInfo.TotalAllocCount;
				for (int panel = 0; panel < 32; ++panel) {
					MenuUI::SectionPanelScope scope;
					MenuUI::SectionPanelScope::BeginSection();
					ImGui::Dummy({ 10, 10 });
				}
				if (checkAllocations)
					require(GImGui->DebugAllocInfo.TotalAllocCount == allocations, "steady-state panels reuse drawing buffers without per-section allocations");
			};
			for (int warmup = 0; warmup < 3; ++warmup)
				frame(drawRepeatedPanels);
			checkAllocations = true;
			frame(drawRepeatedPanels);
		}

		{
			std::string instructions;
			for (int line = 0; line < 24; ++line)
				instructions += "- Keep 100% of the selected settings in SKSE/Plugins/CommunityShaders/SettingsModlist.json with all companion profile files.\n";
			for (const auto& [label, childId] : { std::pair{ "Upscaling FOV Setup Instructions", "##UpscalingFOVSetupInstructions" },
					 std::pair{ "Import / Export Instructions", "##VisualsImportExportInstructions" } }) {
				float panelWidth = 840, font = 13, offset = 0;
				bool expanded = false;
				ImGuiWindow* instructionsWindow = nullptr;
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					ImGui::BeginChild("InstructionsFixture", { panelWidth, 500 });
					ImGui::Dummy({ 0, offset });
					auto* parent = ImGui::GetCurrentWindow();
					parent->StateStorage.SetInt(parent->GetID(label), expanded);
					ImGui::PushTextWrapPos(75);
					const auto wrapDepth = parent->DC.TextWrapPosStack.Size;
					const auto windowDepth = GImGui->CurrentWindowStack.Size;
					MenuUI::InstructionsPanel(label, childId, instructions.c_str());
					require(ImGui::GetCurrentWindow() == parent && GImGui->CurrentWindowStack.Size == windowDepth &&
								parent->DC.TextWrapPosStack.Size == wrapDepth && parent->DC.TextWrapPos == 75,
						"instructions restore the parent window and wrapping state");
					require(parent->DC.ChildWindows.Size == (expanded ? 1 : 0), "collapsed instructions do not create a scrolling child");
					instructionsWindow = expanded ? parent->DC.ChildWindows.back() : nullptr;
					ImGui::PopTextWrapPos();
					ImGui::EndChild();
					ImGui::PopFont();
				};
				for (const float instructionWidth : { 360.0f, 840.0f })
					for (const float instructionFont : { 13.0f, 27.0f }) {
						panelWidth = instructionWidth;
						font = instructionFont;
						for (const bool open : { false, true, false }) {
							expanded = open;
							frame(draw);
							frame(draw);
							if (!open)
								continue;
							require(instructionsWindow->ScrollMax.x == 0 && instructionsWindow->ScrollMax.y > 0 && instructionsWindow->ScrollbarY,
								"instructions wrap long paths and retain vertical scrolling at narrow and large-font sizes");
							require(instructionsWindow->DC.TextWrapPosStack.empty() && VisibleTextIndices(instructionsWindow->ClipRect) > 0,
								"expanded instructions render text and restore the child's wrapping state");
						}
					}
				expanded = true;
				offset = 800;
				frame(draw);
				frame(draw);
				require(instructionsWindow->SkipItems && instructionsWindow->DC.TextWrapPosStack.empty(),
					"offscreen instructions skip text layout without leaking window or wrap state");
			}
		}

		{
			MenuUI::ProfileExchangeState exchange;
			require(exchange.includeVisuals && exchange.includeInterface, "Visuals exchange includes appearance and interface by default");
			exchange.name = "My shared profile";
			exchange.source = std::filesystem::current_path() / "profile.json";
			int imports = 0, exports = 0;
			float exchangeWidth = 620, font = 22;
			bool modFolder = false;
			bool missingExportFolder = false;
			const char* blocked = nullptr;
			const auto draw = [&] {
				Util::controls.clear();
				ImGui::PushFont(ImGui::GetFont(), font);
				ImGui::BeginChild("UnifiedProfileExchange", { exchangeWidth, 600 });
				const auto colors = GImGui->ColorStack.Size;
				const auto disabled = GImGui->DisabledStackSize;
				MenuUI::DrawProfileExchange(exchange, "Share Visuals", std::filesystem::current_path(), modFolder, blocked, [&](const auto&, const auto&) { ++imports; }, [&](const auto&, const auto&) { ++exports; }, modFolder && !missingExportFolder ? std::filesystem::current_path() / "Exports" : std::filesystem::path{});
				require(colors == GImGui->ColorStack.Size && disabled == GImGui->DisabledStackSize, "unified exchange restores ImGui state");
				require(ImGui::GetScrollMaxX() == 0, "unified exchange has no horizontal overflow");
				ImGui::EndChild();
				ImGui::PopFont();
			};
			for (float panelWidth : { 620.f, 850.f })
				for (float fontSize : { 18.f, 27.f })
					for (int variant : { 0, 1, 2, 3 }) {
						const int mode = variant % 2;
						modFolder = variant >= 2;
						exchangeWidth = panelWidth;
						font = fontSize;
						exchange.mode = mode;
						frame(draw);
						frame(draw);
						const auto* label = mode ? (modFolder ? "Export mod folder" : "Export profile") : (modFolder ? "Import settings" : "Import profile");
						const auto action = Util::controls.at(label);
						require(action.GetWidth() <= exchangeWidth && action.GetHeight() > 0, "unified exchange action fits");
						const auto previous = imports + exports;
						click(action.GetCenter(), draw);
						require(imports + exports == previous + 1, "unified exchange dispatches its selected action once");
						blocked = "Measurement running";
						frame(draw);
						click(Util::controls.at(label).GetCenter(), draw);
						require(imports + exports == previous + 1, "blocked exchange cannot dispatch");
						blocked = nullptr;
					}
			modFolder = true;
			exchange.mode = 0;
			exchange.includeVisuals = false;
			exchange.includeInterface = true;
			exchange.name.clear();
			frame(draw);
			require(!Util::controls.contains("Enter a profile name using the keyboard."), "interface-only import hides the unused profile name");
			const auto beforeImport = imports;
			click(Util::controls.at("Import settings").GetCenter(), draw);
			require(imports == beforeImport + 1, "interface-only import needs no profile name");
			exchange.includeInterface = false;
			frame(draw);
			click(Util::controls.at("Import settings").GetCenter(), draw);
			require(imports == beforeImport + 1, "an empty domain selection cannot import");
			exchange.includeInterface = true;
			exchange.mode = 1;
			exchange.name = "Interface";
			missingExportFolder = true;
			frame(draw);
			const auto beforeExport = exports;
			click(Util::controls.at("Export mod folder").GetCenter(), draw);
			require(exports == beforeExport, "an unavailable default folder does not permit an invalid export");
			exchange.exportPicker.directory = std::filesystem::current_path();
			frame(draw);
			click(Util::controls.at("Export mod folder").GetCenter(), draw);
			require(exports == beforeExport + 1, "a chosen folder works when the default is unavailable");
		}

		{
			namespace Presets = MenuUI::AdaptiveBalancePresets;
			Presets::ExportFolder folder;
			std::string error;
			const auto root = std::filesystem::current_path();
			require(Presets::SetExportFolder(folder, Util::PathToUtf8(root), error), "existing export folder accepted");
			const auto saved = folder.directory;
			require(!Presets::SetExportFolder(folder, "relative/folder", error) && folder.directory == saved,
				"invalid folder preserves the destination");
			require(Presets::SetExportFolder(folder, {}, error) && folder.directory.empty(), "default export folder restored");
		}

		{
			MenuUI::ProfileExchangeState exchange;
			exchange.name = "Preset";
			float fieldY = 80, font = 22;
			const auto draw = [&] {
				ImGui::PushFont(ImGui::GetFont(), font);
				ImGui::SetCursorScreenPos({ 100, fieldY });
				ImGui::PushID("KeyboardFixture");
				MenuUI::DrawProfileName(exchange);
				ImGui::PopID();
				ImGui::PopFont();
			};
			for (const float size : { 18.f, 27.f, 40.f }) {
				font = size;
				for (const float y : { 80.f, 350.f, 620.f }) {
					fieldY = y;
					frame(draw);
					click(Util::controls.at("Enter a profile name using the keyboard.").GetCenter(), draw);
					frame(draw);
					require(!GImGui->OpenPopupStack.empty(), "activating a profile name opens the virtual keyboard");
					const auto* popup = GImGui->OpenPopupStack.back().Window;
					const ImRect keyboard(popup->Pos, { popup->Pos.x + popup->Size.x, popup->Pos.y + popup->Size.y });
					const auto field = Util::controls.at("Enter a profile name using the keyboard.");
					require(!keyboard.Overlaps(field), "keyboard must not cover the profile name at any supported font size or field position");
					require(popup->ScrollMax.x == 0 && popup->ScrollMax.y == 0, "keyboard keys and actions must fit without scrolling");
					const auto before = exchange.name;
					click(Util::controls.at("q").GetCenter(), draw);
					require(exchange.nameDraft == before + "q", "laser-compatible key buttons update the visible draft");
					click(Util::controls.at("Done").GetCenter(), draw);
					require(exchange.name == before + "q" && GImGui->OpenPopupStack.empty(), "Done commits the name and dismisses the keyboard");
				}
			}
		}

		using Viewport = MenuUI::DevBenchViewport;
		bool allowScroll = true;
		auto drawScrollable = [&](const char* tab = "content", const char* window = "ScrollContent") {
			Viewport outer("ScrollTest", "legacy", allowScroll);
			ImGui::BeginChild(window, { 0, 250 });
			{
				Viewport inner("ScrollTest", tab, allowScroll);
				ImGui::Dummy({ 1, 2000 });
			}
			ImGui::EndChild();
		};
		auto drawScroll = [&] { drawScrollable(); };
		frame(drawScroll);
		frame(drawScroll);
		auto viewport = Viewport::Describe(true);
		require(viewport["fresh"] && viewport["tab"] == "content" && viewport["scrollMaxY"].get<float>() > 1000, "innermost viewport owns scroll observation");
		require(!Viewport::Describe(false)["fresh"].get<bool>(), "closed menu cannot report a fresh viewport");
		for (double ratio : { -1.0, 1.001, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN() })
			require(!Viewport::Scroll("ScrollTest", "content", ratio), "invalid scroll ratio rejected");
		require(!Viewport::Scroll("Missing", "content", 1) && !Viewport::Scroll("ScrollTest", "legacy", 1), "foreign or outer viewport scroll rejected");
		require(Viewport::Scroll("ScrollTest", "content", 1), "bottom scroll accepted");
		require(!Viewport::Scroll("ScrollTest", "content", 0), "pending request cannot be overwritten");
		frame(drawScroll);
		frame(drawScroll);
		viewport = Viewport::Describe(true);
		require(viewport["appliedGeneration"] == viewport["requestedGeneration"] && !viewport["pending"].get<bool>() &&
					std::abs(viewport["scrollY"].get<float>() - viewport["scrollMaxY"].get<float>()) < 1,
			"accepted scroll reaches the observed bottom");
		const auto applied = viewport["appliedGeneration"];
		require(Viewport::Scroll("ScrollTest", "content", 0), "navigation cancellation fixture accepted");
		frame([&] { drawScrollable("other"); });
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied && !Viewport::Describe(true)["pending"].get<bool>(), "navigation cancels an unapplied scroll");
		require(Viewport::Scroll("ScrollTest", "content", 0), "measurement guard fixture accepted");
		allowScroll = false;
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied, "measurement begun before rendering blocks pending scroll");
		allowScroll = true;
		require(Viewport::Scroll("ScrollTest", "content", 0), "expired frame fixture accepted");
		for (int i = 0; i < 3; ++i)
			frame([] {});
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied, "request cannot survive an absent UI viewport");
		frame(drawScroll);
		frame(drawScroll);
		require(Viewport::Scroll("ScrollTest", "content", 0), "window ownership fixture accepted");
		frame([&] { drawScrollable("content", "OtherScrollContent"); });
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied, "identical page and tab cannot transfer a scroll to another window");
		for (int i = 0; i < 3; ++i)
			frame([] {});
		require(!Viewport::Describe(true)["fresh"].get<bool>() && !Viewport::Scroll("ScrollTest", "content", 0), "absent viewport loses freshness before the wall-clock timeout");
		frame(drawScroll);
		auto drawParent = [&] { Viewport outer("ScrollTest", "legacy", true); ImGui::Dummy({ 1, 2000 }); };
		frame(drawParent);
		frame(drawParent);
		require(Viewport::Scroll("ScrollTest", "legacy", 0), "new nested viewport fixture accepted");
		frame(drawScroll);
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied && Viewport::Describe(true)["tab"] == "content", "a parent cannot consume a request after nested content becomes the active viewport");
		require(Viewport::Scroll("ScrollTest", "content", 0), "menu closure fixture accepted");
		Viewport::Invalidate();
		require(!Viewport::Describe(false)["pending"].get<bool>() && !Viewport::Describe(true)["fresh"].get<bool>() && !Viewport::Scroll("ScrollTest", "content", 0), "closure and reopening require a newly rendered viewport");
		frame(drawScroll);
		require(Viewport::Describe(true)["fresh"].get<bool>(), "reopened viewport becomes fresh after rendering");
		frame([&] { Viewport scope("ScrollTest", "content", true); Viewport::Invalidate(); });
		require(!Viewport::Describe(true)["fresh"].get<bool>(), "an invalidated scope cannot republish stale state on destruction");
		frame(drawScroll);
		require(Viewport::Scroll("ScrollTest", "content", 0), "context replacement fixture accepted");
		auto* originalContext = ImGui::GetCurrentContext();
		ImGui::SetCurrentContext(ImGui::CreateContext());
		require(!Viewport::Describe(true)["fresh"].get<bool>() && !Viewport::Describe(true)["pending"].get<bool>() && !Viewport::Scroll("ScrollTest", "content", 0), "a different ImGui context cannot use prior observations or requests");

		ImGui::DestroyContext();
		ImGui::SetCurrentContext(originalContext);
		frame(drawScroll);
		require(Viewport::Describe(true)["appliedGeneration"] == applied, "context replacement cancels the old request");
		ImGui::SetCurrentContext(nullptr);
		require(!Viewport::Describe(true)["fresh"].get<bool>() && !Viewport::Scroll("ScrollTest", "content", 0), "absent ImGui context fails closed without dereferencing it");
		ImGui::SetCurrentContext(originalContext);
		frame([&] { Viewport legacy("LegacyTest", "legacy", true); ImGui::Dummy({ 1, 2000 }); });
		require(Viewport::Describe(true)["page"] == "LegacyTest" && Viewport::Describe(true)["tab"] == "legacy", "untabbed content remains observable");

		bool showExtra = true;
		auto drawPage = [&] {
			MenuUI::SettingsPage page("TestPage", { { "mode", "Mode", "Choose the rendering mode." },
													  { "look", "Look", "Refine appearance." },
													  { "extra", "Extra", "Optional controls.", {}, showExtra } });
			if (page.Is("mode"))
				ImGui::TextUnformatted("Mode controls");
		};
		frame(drawPage);
		frame(drawPage);
		require(MenuUI::SettingsPage::Selected("TestPage") == "overview", "overview is default");
		require(Viewport::Scroll("TestPage", "overview", 0), "tab round trip fixture accepted");
		require(MenuUI::SettingsPage::Navigate("TestPage", "look") && MenuUI::SettingsPage::Navigate("TestPage", "overview"), "tab round trip queued before rendering");
		require(!Viewport::Describe(true)["pending"].get<bool>() && !Viewport::Describe(true)["fresh"].get<bool>() && !Viewport::Scroll("TestPage", "overview", 0), "queued navigation immediately invalidates the old viewport even after a round trip");
		frame(drawPage);
		frame(drawPage);
		require(!MenuUI::SettingsPage::Navigate("Missing", "mode"), "unknown page rejected");
		require(!MenuUI::SettingsPage::Navigate("TestPage", "missing"), "unknown tab rejected");
		const auto card = Util::controls.at("Choose the rendering mode.");
		click(card.GetCenter(), drawPage);
		frame(drawPage);
		frame(drawPage);
		require(MenuUI::SettingsPage::Selected("TestPage") == "mode", "card opens matching tab");
		click(Util::controls.at("Start here. Choose a card to open its settings.").GetCenter(), drawPage);
		frame(drawPage);
		frame(drawPage);
		require(MenuUI::SettingsPage::Selected("TestPage") == "overview", "Overview tab returns to its own overview");

		{
			bool allowNavigation = true, showFirst = true;
			const auto direct = [&] {
				MenuUI::SettingsPage page("DirectSettings", { { "hidden", "Hidden", "Hidden section", {}, false }, { "blocked", "Blocked", "Disabled section", {}, true, true, nullptr, nullptr, nullptr, true, true, "Unavailable" }, { "first", "First", "First settings", {}, showFirst }, { "second", "Second", "Second settings" } }, "", "", [&](std::string_view) { return allowNavigation; });
			};
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "overview", "default mode retains the Overview page");
			globals::menu->settings.HideOverviewTabs = true;
			allowNavigation = false;
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "overview", "hiding Overview cannot bypass a navigation lock");
			allowNavigation = true;
			frame(direct);
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "first", "direct entry skips hidden and disabled sections");
			for (const auto& page : MenuUI::SettingsPage::Describe())
				if (page["page"] == "DirectSettings")
					require(!page["tabs"][0]["showTab"].get<bool>(), "hidden Overview is absent from the visible tab inventory");
			require(MenuUI::SettingsPage::Navigate("DirectSettings", "second"), "explicit detail navigation remains available");
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "second", "the previous active tab cannot overwrite a requested detail");
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "second", "the requested detail survives ImGui's deferred tab selection");
			require(MenuUI::SettingsPage::Open("DirectSettings") && MenuUI::SettingsPage::Selected("DirectSettings") == "second", "reopening retains the session detail tab");
			require(MenuUI::SettingsPage::Select("DirectSettings", "overview"), "legacy Overview routes remain usable");
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "first", "legacy Overview routes open the first available section");
			showFirst = false;
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "second", "a removed selection falls back to an available detail");
			globals::menu->settings.HideOverviewTabs = false;
			frame(direct);
			require(MenuUI::SettingsPage::Selected("DirectSettings") == "second", "showing Overview again does not discard the current detail");
			require(MenuUI::SettingsPage::Navigate("DirectSettings", "overview"), "Overview returns when the preference is disabled");
			frame(direct);

			const auto explain = [&] {
				MenuUI::SettingsPage page("DirectExplanation", { { .id = "about", .title = "How it works", .description = "Explanation fixture", .content = MenuUI::SectionContent::Explanation } });
				if (page.Is("about"))
					MenuUI::DetailText("This feature has no additional options.");
			};
			frame(explain);
			require(MenuUI::SettingsPage::Selected("DirectExplanation") == "overview", "explanation pages retain tiles in the default mode");
			globals::menu->settings.HideOverviewTabs = true;
			for (const float size : { 13.f, 22.f }) {
				const auto sized = [&] {
					ImGui::PushFont(ImGui::GetFont(), size);
					ImGui::BeginChild("ExplanationPanel", { 420, 550 });
					explain();
					ImGui::EndChild();
					ImGui::PopFont();
				};
				frame(sized);
				frame(sized);
				require(MenuUI::SettingsPage::Selected("DirectExplanation") == "about", "explanations open directly");
				for (const auto& page : MenuUI::SettingsPage::Describe())
					if (page["page"] == "DirectExplanation") {
						require(page["inlineExplanation"].get<bool>(), "explanation-only pages use the direct presentation");
						for (const auto& tab : page["tabs"])
							require(!tab["showTab"].get<bool>(), "explanation-only pages have no redundant text tabs");
					}
				require(MenuUI::SettingsPage::Navigate("DirectExplanation", "performance"), "inline explanations retain performance tools");
				frame(sized);
				frame(sized);
				click(Util::controls.at("Return to the feature explanation.").GetCenter(), sized);
				frame(sized);
				require(MenuUI::SettingsPage::Selected("DirectExplanation") == "about", "the back button returns from tools without a redundant tab");
			}
			const auto continuous = [&] { MenuUI::SettingsPage page("DirectContinuous", {}); };
			frame(continuous);
			require(MenuUI::SettingsPage::Selected("DirectContinuous") == "overview", "single-page screens keep their actual content");
			const auto performance = [&] { DrawUiReviewPage("Performance", true); };
			frame(performance);
			require(MenuUI::SettingsPage::Selected("Performance") == "presets", "Performance opens its first actual tab");
			require(MenuUI::SettingsPage::Select("PerformanceTuning", "tuning") && MenuUI::SettingsPage::Open("Performance") &&
						MenuUI::SettingsPage::Selected("Performance") == "tuning",
				"Performance remembers selections made inside its other hosts");
			const auto tools = [&] { DrawUiReviewPage("DevTools", true); };
			frame(tools);
			require(MenuUI::SettingsPage::Select("DevTools", "logging") && MenuUI::SettingsPage::Open("DevTools") &&
						MenuUI::SettingsPage::Selected("DevTools") == "logging",
				"Dev Tools retains its selected detail on reopening");
			const bool previousHideOverview = globals::menu->settings.HideOverviewTabs;
			for (const bool hideOverview : { false, true }) {
				globals::menu->settings.HideOverviewTabs = hideOverview;
				for (const bool developerMode : { false, true }) {
					const auto renderTools = [&] { DrawUiReviewPage("DevTools", developerMode); };
					frame(renderTools);
					require(MenuUI::SettingsPage::Select("DevTools", "testing"), "Stutters is available at Info and Debug");
					frame(renderTools);
					for (const auto& page : MenuUI::SettingsPage::Describe()) {
						if (page["page"] != "DevTools")
							continue;
						for (const auto& tab : page["tabs"]) {
							require(tab["id"] != "stutters", "stutter recording has a redundant tab");
							if (tab["id"] == "overview")
								require(tab["showTab"] == !hideOverview, "Testing navigation ignores the shared Overview preference");
						}
					}
				}
			}
			globals::menu->settings.HideOverviewTabs = previousHideOverview;
			frame(tools);
			MenuUI::SettingsPage::Select("DevTools", "logging");
			for (const bool vr : { false, true }) {
				globals::game::isVR = vr;
				const auto runtimePage = [&] {
					MenuUI::SettingsPage page("Settings", { { "vr_menu", "VR Menu", "VR placement" }, { "behaviour", "Interface", "Menu settings" } });
				};
				MenuUI::SettingsPage::Select("Settings", "overview");
				frame(runtimePage);
				MenuUI::SettingsPage::Select("Settings", "overview");
				frame(runtimePage);
				require(MenuUI::SettingsPage::Selected("Settings") == (vr ? "vr_menu" : "behaviour"), "default navigation respects SE/AE and VR availability");
			}
			globals::game::isVR = false;
			require(MenuUI::SettingsPage::Select("Settings", "overview") && MenuUI::SettingsPage::Selected("Settings") == "behaviour",
				"redirected Overview routes recheck the runtime before using retained section metadata");
			globals::game::isVR = true;

			bool showSettings = false, settingsTab = true;
			ImRect explanationNoticeBounds;
			const auto noticePage = [&] {
				ImGui::BeginChild("ExplanationNoticePanel", { 700, 550 });
				{
					MenuUI::PageNoticeScope notices;
					const auto start = ImGui::GetCursorScreenPos();
					const auto width = ImGui::GetContentRegionAvail().x;
					notices.Reserve();
					explanationNoticeBounds = { start, { start.x + width, ImGui::GetCursorScreenPos().y } };
					ImGui::BeginChild("ExplanationNoticeBody", { 0, 0 });
					{
						MenuUI::SettingsPage page("ExplanationNotice", {
																		   { .id = "about", .title = "How it works", .description = "Feature explanation", .content = MenuUI::SectionContent::Explanation },
																		   { .id = "settings", .title = "Settings", .description = "Optional controls", .visible = showSettings, .showTab = settingsTab },
																	   });
						if (page.Is("about"))
							MenuUI::DetailText("Feature explanation body.");
					}
					ImGui::EndChild();
				}
				ImGui::EndChild();
			};
			for (const bool hide : { false, true })
				for (const bool controls : { false, true })
					for (const bool tab : { false, true }) {
						globals::menu->settings.HideOverviewTabs = hide;
						showSettings = controls;
						settingsTab = tab;
						frame(noticePage);
						require(MenuUI::SettingsPage::Select("ExplanationNotice", "overview"), "explanation notice fixture can reopen");
						frame(noticePage);
						frame(noticePage);
						require((VisibleTextIndices(explanationNoticeBounds) > 0) == !controls,
							"tile and direct modes show the no-settings notice only when no visible settings section exists");
						if (hide && controls && !tab)
							require(MenuUI::SettingsPage::Selected("ExplanationNotice") == "overview",
								"Overview remains accessible when it is the only route to settings cards");
					}
			globals::menu->settings.HideOverviewTabs = false;
			globals::game::isVR = true;
			MenuUI::SettingsPage::Select("Settings", "overview");
		}

		int selectedChoice = 0;
		bool parentDisabled = false, narrowChoices = false;
		auto drawChoices = [&] {
			ImGui::BeginChild("Choices", { narrowChoices ? 230.0f : 850.0f, 600 });
			{
				Util::DisableGuard disabled(parentDisabled);
				const MenuUI::Choice choices[]{
					{ "first", "Full resolution", "A finished scene", "First choice help" },
					{ "blocked", "Foveated", "A longer subtitle which must wrap inside a narrow card", "Blocked choice help", false },
					{ "last", "Render scale", "A smaller image", "Last choice help" }
				};
				const int result = MenuUI::ChoiceCards("Mode", selectedChoice, choices);
				if (result >= 0)
					selectedChoice = result;
				MenuUI::DetailNote("A wrapped explanation stays within the available panel width, including narrow windows.");
			}
			ImGui::EndChild();
		};
		frame(drawChoices);
		frame(drawChoices);
		const auto firstChoice = Util::controls.at("First choice help");
		const auto blockedChoice = Util::controls.at("Blocked choice help");
		const auto lastChoice = Util::controls.at("Last choice help");
		require(firstChoice.Min.y == lastChoice.Min.y && firstChoice.GetSize().x == blockedChoice.GetSize().x && firstChoice.GetSize().y == blockedChoice.GetSize().y, "choice cards share width and wrap-aware height");
		click(blockedChoice.GetCenter(), drawChoices);
		require(selectedChoice == 0, "disabled choices cannot apply");
		require((Util::tooltipFlags.at("Blocked choice help") & ImGuiHoveredFlags_AllowWhenDisabled) != 0, "disabled choices still explain their requirements");
		click(lastChoice.GetCenter(), drawChoices);
		require(selectedChoice == 2, "choice card applies the corresponding option");
		parentDisabled = true;
		click(firstChoice.GetCenter(), drawChoices);
		require(selectedChoice == 2, "choice cards honor an outer hardware or runtime guard");
		parentDisabled = false;
		narrowChoices = true;
		frame(drawChoices);
		frame(drawChoices);
		const auto narrowFirst = Util::controls.at("First choice help");
		const auto narrowLast = Util::controls.at("Last choice help");
		require(narrowFirst.Min.x == narrowLast.Min.x && narrowFirst.Max.y < narrowLast.Min.y && narrowFirst.GetSize().y == narrowLast.GetSize().y, "narrow choice cards stack without overlapping and keep equal size");
		click(narrowFirst.GetCenter(), drawChoices);
		require(selectedChoice == 0, "stacked cards retain selection behavior");
		narrowChoices = false;
		selectedChoice = 2;
		frame(drawChoices);
		key(ImGuiKey_Tab, drawChoices);
		key(ImGuiKey_Space, drawChoices);
		require(selectedChoice == 0, "Tab enters keyboard navigation and Space selects a card");
		key(ImGuiKey_Tab, drawChoices);
		key(ImGuiKey_Enter, drawChoices);
		require(selectedChoice == 2, "keyboard navigation skips the disabled choice and Enter selects a card");
		{
			int restoredChoice = -1, restores = 0, selections = 0;
			bool disabled = false;
			float panelWidth = 850;
			ImGuiID firstRestoreId = 0;
			const auto drawRestorableChoices = [&] {
				ImGui::BeginChild("RestorableChoices", { panelWidth, 650 });
				{
					ImGui::PushID("Presets with restore");
					ImGui::PushID("first");
					firstRestoreId = ImGui::GetID("Restore supplied preset");
					ImGui::PopID();
					ImGui::PopID();
					const Util::DisableGuard guard(disabled);
					const MenuUI::Choice choices[]{
						{ .id = "first", .title = "First", .description = "Your saved appearance settings from a supplied modlist preset.", .tooltip = "First preset tile", .restoreTooltip = "Restore first preset" },
						{ .id = "second", .title = "Another supplied preset with a long name", .description = "Another appearance.", .tooltip = "Second preset tile", .restoreTooltip = "Restore second preset" },
						{ .id = "blocked", .title = "Unavailable preset", .description = "Requires another feature.", .tooltip = "Unavailable preset tile", .enabled = false, .restoreTooltip = "Restore unavailable preset" }
					};
					int restored = -1;
					if (MenuUI::ChoiceCards("Presets with restore", 0, choices, nullptr, false, &restored) >= 0)
						++selections;
					if (restored >= 0) {
						restoredChoice = restored;
						++restores;
					}
				}
				ImGui::EndChild();
			};
			for (const float testWidth : { 230.0f, 850.0f }) {
				panelWidth = testWidth;
				frame(drawRestorableChoices);
				frame(drawRestorableChoices);
				for (const auto* label : { "First", "Second" }) {
					const auto tile = Util::controls.at(std::string(label) + " preset tile");
					const auto button = Util::controls.at(label == std::string_view("First") ? "Restore first preset" : "Restore second preset");
					require(tile.Contains(button) && button.GetCenter().x > tile.GetCenter().x && button.GetCenter().y < tile.GetCenter().y,
						"each preset restore action stays in the tile's top-right corner at narrow and wide sizes");
					require(VisibleTextIndices(button) == 0, "wrapped preset names do not overlap the restore icon");
					const int before = restores;
					click(button.GetCenter(), drawRestorableChoices);
					require(restores == before + 1 && restoredChoice == (label == std::string_view("First") ? 0 : 1) && selections == 0,
						"a preset restore click identifies its own tile without also selecting the card");
				}
			}
			const int before = restores;
			click(Util::controls.at("Restore unavailable preset").GetCenter(), drawRestorableChoices);
			require(restores == before, "unavailable presets cannot be restored");
			disabled = true;
			click(Util::controls.at("Restore first preset").GetCenter(), drawRestorableChoices);
			require(restores == before, "preset restoration respects the outer settings mutation guard");
			disabled = false;
			click(Util::controls.at("Second preset tile").GetCenter(), drawRestorableChoices);
			require(selections == 1 && restores == before, "normal preset tile clicks do not restore edits");
			for (int step = 0; step < 6 && GImGui->NavId != firstRestoreId; ++step)
				key(ImGuiKey_Tab, drawRestorableChoices);
			require(GImGui->NavId == firstRestoreId, "preset restore actions are reachable by keyboard");
			key(ImGuiKey_Space, drawRestorableChoices);
			require(restores == before + 1 && restoredChoice == 0 && selections == 1,
				"keyboard activation restores only its targeted preset");
		}
		std::array independentSelections{ true, false };
		for (const float panelWidth : { 230.0f, 550.0f, 1100.0f }) {
			int selected = -1;
			const auto drawPresetRows = [&] {
				ImGui::BeginChild("PresetRows", { panelWidth, 650 });
				std::array choices{
					MenuUI::Choice{ "automatic", "Automatic", "Choose for this hardware.", "Automatic row" },
					MenuUI::Choice{ "performance", "Performance", "Prioritise frame time.", "Performance row" },
					MenuUI::Choice{ "balanced", "Balanced", "Balance cost and quality.", "Balanced row" },
					MenuUI::Choice{ "quality", "Quality", "Prioritise rendering quality.", "Quality row" },
					MenuUI::Choice{ "user", "MyPerformance", "Your saved performance choices.", "Custom row" }
				};
				choices.back().startNewRow = true;
				const int clicked = MenuUI::ChoiceCards("Preset rows", selected, choices, nullptr, true);
				if (clicked >= 0)
					selected = clicked;
				ImGui::EndChild();
			};
			frame(drawPresetRows);
			frame(drawPresetRows);
			const auto automatic = Util::controls.at("Automatic row");
			const auto quality = Util::controls.at("Quality row");
			const auto custom = Util::controls.at("Custom row");
			require(std::abs(custom.GetSize().x - automatic.GetSize().x) < .01f && std::abs(custom.GetSize().y - automatic.GetSize().y) < .01f &&
						custom.Min.x == automatic.Min.x && custom.Min.y > quality.Max.y,
				"custom preset starts a separate row with the same card size at every panel width");
			click(custom.GetCenter(), drawPresetRows);
			require(selected == 4, "explicit row breaks preserve the original choice index");
		}
		int openedFeature = -1;
		const auto drawIndependentChoices = [&] {
			const MenuUI::Choice choices[]{
				{ "one", "Feature one", "First feature", "First preset feature", true, independentSelections[0], { .2f, .6f, .9f, 1 } },
				{ "two", "Feature two", "Second feature", "Second preset feature", true, independentSelections[1], { .2f, .6f, .9f, 1 } }
			};
			int doubleClicked = -1;
			const int clicked = MenuUI::ChoiceCards("Included features", -1, choices, &doubleClicked);
			if (doubleClicked >= 0) {
				independentSelections[doubleClicked] = !independentSelections[doubleClicked];
				openedFeature = doubleClicked;
			} else if (clicked >= 0)
				independentSelections[clicked] = !independentSelections[clicked];
		};
		frame(drawIndependentChoices);
		click(Util::controls.at("Second preset feature").GetCenter(), drawIndependentChoices);
		require(independentSelections[0] && independentSelections[1], "selecting one preset tile must preserve the other selections");
		io.DeltaTime = io.MouseDoubleClickTime + .01f;
		frame(drawIndependentChoices);
		io.DeltaTime = 1.0f / 60;
		click(Util::controls.at("Second preset feature").GetCenter(), drawIndependentChoices);
		require(independentSelections[0] && !independentSelections[1], "clicking a selected preset tile again must deselect only that tile");
		io.DeltaTime = io.MouseDoubleClickTime + .01f;
		frame(drawIndependentChoices);
		io.DeltaTime = 1.0f / 60;
		click(Util::controls.at("Second preset feature").GetCenter(), drawIndependentChoices);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		frame(drawIndependentChoices);
		require(openedFeature == 1 && !independentSelections[1], "double-click opens the feature and undoes the first click's tile toggle");
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		frame([] {});
		for (const bool vr : { false, true }) {
			globals::game::isVR = vr;
			const auto drawRuntimeSettings = [] {
				MenuUI::SettingsPage page("Settings", { { "hotkeys", "Bindings", "Keyboard settings" },
														  { "vr_menu", "VR Menu", "Headset settings" },
														  { "vr_controls", "VR Controls", "Controller settings" },
														  { "desktop", "Desktop Mirror", "Mirror settings" } });
			};
			frame(drawRuntimeSettings);
			for (const char* section : { "vr_menu", "vr_controls", "desktop" })
				require(MenuUI::SettingsPage::Navigate("Settings", section) == vr, "VR settings routes must be unavailable on SE/AE");
			for (const auto& page : MenuUI::SettingsPage::Describe())
				if (page["page"] == "Settings")
					require(page["tabs"].size() == (vr ? 5 : 2), "unsupported VR sections must not appear as tabs or overview cards");
			MenuUI::SettingsPage::Select("Settings", "overview");
		}
		{
			int noticeCount = 0;
			bool showDialog = false;
			float panelWidth = 800, fontScale = 1;
			ImRect noticeBounds;
			ImVec2 controlPosition;
			float tabsY = 0, contentHeight = 0;
			const auto drawNotices = [&] {
				ImGui::PushFont(ImGui::GetFont(), 13 * fontScale);
				ImGui::BeginChild("NoticePage", { panelWidth, 600 });
				{
					MenuUI::PageNoticeScope notices;
					ImGui::TextUnformatted("Settings");
					if (noticeCount > 1)
						Util::Text::WrappedWarning("%s required.", "Restart");
					const auto start = ImGui::GetCursorScreenPos();
					const float width = ImGui::GetContentRegionAvail().x;
					notices.Reserve();
					tabsY = ImGui::GetCursorScreenPos().y;
					noticeBounds = { start, { start.x + width, tabsY } };
					ImGui::BeginChild("NoticeBody", { 0, 0 });
					{
						MenuUI::SettingsPage page("NoticeFixture", { { "controls", "Controls", "Test controls" } });
						if (page.Is("controls")) {
							contentHeight = ImGui::GetContentRegionAvail().y;
							if (noticeCount > 0)
								MenuUI::PageNotice("Theme edits are not saved. Use Save Theme or Save As New Theme in Settings > Theme. Longer notification text must stay in the header at narrow widths.", MenuUI::NoticeKind::Pending);
							for (int i = 2; i < noticeCount; ++i)
								Util::Text::WrappedError("Action %d failed.", i);
							ImGui::Button("Stable control");
							controlPosition = ImGui::GetItemRectMin();
							if (showDialog)
								ImGui::OpenPopup("Notice dialog");
							if (ImGui::BeginPopupModal("Notice dialog")) {
								const float before = ImGui::GetCursorPosY();
								Util::Text::WrappedError("%s", "Dialog error stays here.");
								require(ImGui::GetCursorPosY() > before, "dialog feedback remains inside its dialog");
								ImGui::CloseCurrentPopup();
								ImGui::EndPopup();
							}
						}
					}
					ImGui::EndChild();
				}
				ImGui::EndChild();
				ImGui::PopFont();
			};
			frame(drawNotices);
			require(MenuUI::SettingsPage::Select("NoticeFixture", "controls"), "notification fixture selects its controls");
			for (const float noticeWidth : { 800.0f, 360.0f })
				for (const float scale : { 1.0f, 1.8f }) {
					panelWidth = noticeWidth;
					fontScale = scale;
					noticeCount = 0;
					for (int i = 0; i < 3; ++i) frame(drawNotices);
					const auto expectedControl = controlPosition;
					const float expectedTabs = tabsY, expectedHeight = contentHeight;
					for (const int count : { 1, 2, 4, 0 }) {
						noticeCount = count;
						frame(drawNotices);
						require(controlPosition.x == expectedControl.x && controlPosition.y == expectedControl.y && tabsY == expectedTabs && contentHeight == expectedHeight,
							"notices must not shift tabs, controls or the scrolling viewport");
						require((VisibleTextIndices(noticeBounds) > 0) == (count > 0), "notices render above tabs and disappear without stale text");
					}
				}
			showDialog = true;
			frame(drawNotices);
			require(VisibleTextIndices(noticeBounds) == 0, "dialog errors must not leak into the page header");
		}
		frame(drawPage);

		require(MenuUI::SettingsPage::Navigate("TestPage", "extra"), "visible tab accepted");
		frame(drawPage);
		frame(drawPage);
		showExtra = false;
		frame(drawPage);
		frame(drawPage);
		require(MenuUI::SettingsPage::Selected("TestPage") == "overview", "hidden tab falls back");
		require(!MenuUI::SettingsPage::Navigate("TestPage", "extra"), "hidden tab rejected");
		MenuUI::SettingsPage::Select("TestPage", "overview");
		frame(drawPage);
		Feature feature{ "FeaturePage" };
		{
			bool callbackDisabled = false;
			int callbacks = 0;
			feature.settingsEnabled = false;
			const auto drawDisabledFeature = [&] {
				MenuUI::FeatureScope scope(&feature, [&] {
					++callbacks;
					require(!(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled), "shared activation controls precede the feature dependency guard");
					return callbackDisabled;
				});
				MenuUI::SettingsPage page("Ignored", { { "look", "Look", "Appearance" }, { "more", "More", "Additional settings" } });
				const auto selected = MenuUI::SettingsPage::Selected("FeaturePage");
				const bool settings = selected == "look" || selected == "more";
				require(bool(GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled) == (callbackDisabled || (settings && !feature.settingsEnabled)),
					"disabled features grey their settings while keeping navigation and tools available");
			};
			frame(drawDisabledFeature);
			for (const char* section : { "overview", "look", "more", "performance", "profiling" }) {
				require(MenuUI::SettingsPage::Navigate("FeaturePage", section), "disabled feature sections remain reachable");
				const int before = callbacks;
				frame(drawDisabledFeature);
				require(callbacks == before + 1, "shared controls draw once per page");
			}
			callbackDisabled = true;
			frame(drawDisabledFeature);
			feature.settingsEnabled = true;
			callbackDisabled = false;
			MenuUI::SettingsPage::Select("FeaturePage", "look");
			frame(drawDisabledFeature);
		}
		frame([&] { MenuUI::FeatureScope scope(&feature); MenuUI::SettingsPage page("Ignored", {{"look", "Look", "Appearance"}}); });
		require(MenuUI::SettingsPage::Navigate("FeaturePage", "performance"), "performance tab retained");
		require(MenuUI::SettingsPage::Selected("TestPage") == "overview", "pages keep independent navigation");

		auto drawPerformance = [&] {
			MenuUI::FeatureScope scope(&feature);
			MenuUI::SettingsPage page("Ignored", { { "look", "Look", "Appearance" } });
		};
		globals::profiler = nullptr;
		const int initialProfilingDraws = ProfilingRenderer::draws;
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(PerformanceTuningRenderer::draws > 0 && ProfilingRenderer::draws == initialProfilingDraws, "measurement panel does not open profiling");
		require(PerformanceTuningRenderer::feature == "FeaturePage", "measurement receives the selected feature");
		globals::profiler = &globals::profilerStorage;
		MenuUI::SettingsPage::Select("FeaturePage", "overview");
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		const auto measurementCard = Util::controls.at("Tune this feature: compare its performance cost with the current settings.");
		const auto setupCard = Util::controls.at("Appearance");
		require(measurementCard.Max.y < setupCard.Min.y, "measurement icon remains in the tab bar above the setup cards");
		require(MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "live profiling remains reachable alongside performance tuning");
		MenuUI::SettingsPage::Select("FeaturePage", "overview");
		const int measurementsBefore = PerformanceTuningRenderer::draws;
		int profilingBefore = ProfilingRenderer::draws;
		click(measurementCard.GetCenter(), drawPerformance);
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(MenuUI::SettingsPage::Selected("FeaturePage") == "performance" && PerformanceTuningRenderer::draws > measurementsBefore, "measurement icon opens the shared suite");
		require(ProfilingRenderer::draws == profilingBefore, "measurement suite does not invoke a separate profiling mode selector");
		auto profilingCardIsActive = [&] {
			const auto& sections = MenuUI::navigation.at("FeaturePage").sections;
			const auto profilingCard = std::ranges::find_if(sections, [](const auto& section) { return std::string_view(section.id) == "profiling"; });
			require(profilingCard != sections.end() && profilingCard->visible, "supported profiling icon must remain visible");
			return profilingCard->active;
		};
		globals::profilerStorage.enabled = false;
		MenuUI::SettingsPage::Select("FeaturePage", "overview");
		Util::controls.clear();
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		const auto* disabledProfilingHelp = ProfilingRenderer::GetProfilingDisabledReason();
		require(!profilingCardIsActive(), "off profiling keeps its icon disabled");
		require(Util::tooltipFlags.at(disabledProfilingHelp) & ImGuiHoveredFlags_AllowWhenDisabled, "disabled profiling retains its enable-on-main-page tooltip");
		profilingBefore = ProfilingRenderer::draws;
		click(Util::controls.at(disabledProfilingHelp).GetCenter(), drawPerformance);
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(MenuUI::SettingsPage::Selected("FeaturePage") == "overview" && ProfilingRenderer::draws == profilingBefore, "disabled profiling icon must not open");
		require(!MenuUI::SettingsPage::Navigate("FeaturePage", "profiling") && !MenuUI::SettingsPage::Select("FeaturePage", "profiling"), "direct navigation cannot bypass the main profiling switch");
		globals::profilerStorage.enabled = true;
		require(MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "enabling profiling unlocks direct navigation before cached icons redraw");
		MenuUI::SettingsPage::Select("FeaturePage", "overview");
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(profilingCardIsActive(), "main profiling switch makes the feature controls available");
		click(Util::controls.at("Profile this feature: open its live CPU and GPU timings.").GetCenter(), drawPerformance);
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(MenuUI::SettingsPage::Selected("FeaturePage") == "profiling" && ProfilingRenderer::draws > profilingBefore, "enabled profiling icon opens its controls");
		profilingBefore = ProfilingRenderer::draws;
		globals::profilerStorage.enabled = false;
		for (const auto& page : MenuUI::SettingsPage::Describe())
			if (page["page"] == "FeaturePage")
				for (const auto& tab : page["tabs"])
					if (tab["id"] == "profiling")
						require(tab["enabled"] == false && tab["disabledReason"] == disabledProfilingHelp, "inactive-page metadata follows the live main switch");
		require(!MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "the live switch blocks navigation before cached icon state refreshes");
		frame(drawPerformance);
		require(!profilingCardIsActive() && MenuUI::SettingsPage::Selected("FeaturePage") == "overview" && ProfilingRenderer::draws == profilingBefore, "switching profiling off closes an open feature view");
		globals::profilerStorage.enabled = true;
		globals::profilerStorage.initialized = false;
		frame(drawPerformance);
		require(!profilingCardIsActive() && !MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "uninitialized profiler keeps a visible disabled icon");
		globals::profiler = nullptr;
		frame(drawPerformance);
		require(!profilingCardIsActive() && !MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "unavailable profiler cannot be opened");
		globals::profiler = &globals::profilerStorage;
		globals::profilerStorage.initialized = true;
		globals::profilerStorage.enabled = true;
		feature.supportsMeasurement = true;
		{
			Feature terrain{ "TerrainTessellation" };
			auto drawTerrain = [&] {
				MenuUI::FeatureScope scope(&terrain);
				MenuUI::SettingsPage page("TerrainTessellation", { { "quality", "Quality", "Terrain quality" },
																	 { "surface", "Surface", "Terrain surface" },
																	 { "coverage", "Coverage", "Terrain coverage" },
																	 { "material", "Materials", "Terrain materials" } });
			};
			const bool wasVR = globals::game::isVR;
			for (const bool vr : { false, true }) {
				globals::game::isVR = vr;
				Util::controls.clear();
				for (int i = 0; i < 3; ++i) frame(drawTerrain);
				const auto& sections = MenuUI::navigation.at("TerrainTessellation").sections;
				const auto tool = std::ranges::find_if(sections, [](const auto& section) { return std::string_view(section.id) == "profiling"; });
				require(tool != sections.end() && tool->visible && tool->active && !tool->showTab,
					"terrain must expose its trailing profiler icon before timing samples exist");
				const auto icon = Util::controls.at("Profile this feature: open its live CPU and GPU timings.");
				require(icon.Max.y < Util::controls.at("Terrain quality").Min.y, "terrain profiler icon must appear in the tab bar");
				click(icon.GetCenter(), drawTerrain);
				frame(drawTerrain);
				require(MenuUI::SettingsPage::Selected("TerrainTessellation") == "profiling" && ProfilingRenderer::feature == "TerrainTessellation",
					"terrain profiler icon must open terrain timings");
				globals::profilerStorage.enabled = false;
				Util::controls.clear();
				frame(drawTerrain);
				require(Util::controls.contains(disabledProfilingHelp) && !MenuUI::SettingsPage::Navigate("TerrainTessellation", "profiling"),
					"disabled terrain profiling must retain its visible icon without starting capture");
				globals::profilerStorage.enabled = true;
			}
			globals::game::isVR = wasVR;
		}
		MenuUI::SettingsPage::Select("TestPage", "performance");
		for (int i = 0; i < 3; ++i) frame(drawPage);
		require(PerformanceTuningRenderer::globalDraws > 0, "non-feature pages open the global measurement view");
		const int inactiveBeforeProfiling = PerformanceTuningRenderer::inactiveNotifications;
		ProfilingRenderer::inspect = [&] {
			require(PerformanceTuningRenderer::inactiveNotifications > inactiveBeforeProfiling, "leaving tuning releases temporary capture before independent profiling controls draw");
		};
		MenuUI::SettingsPage::Select("TestPage", "profiling");
		for (int i = 0; i < 3; ++i) frame(drawPage);
		require(ProfilingRenderer::globalDraws > 0, "non-feature pages open the global profiling view");
		ProfilingRenderer::inspect = {};

		feature.supportsMeasurement = false;
		MenuUI::SettingsPage::Select("FeaturePage", "performance");
		Util::controls.clear();
		const int measurementsBeforeRemoval = PerformanceTuningRenderer::draws;
		const int inactiveBeforeRemoval = PerformanceTuningRenderer::inactiveNotifications;
		frame(drawPerformance);
		require(PerformanceTuningRenderer::inactiveNotifications > inactiveBeforeRemoval, "removing tuning releases temporary capture when selection falls back");
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(MenuUI::SettingsPage::Selected("FeaturePage") == "overview", "removing tuning returns a previously selected measurement tab to overview");
		require(!MenuUI::SettingsPage::Navigate("FeaturePage", "performance") && !Util::controls.contains("Tune this feature: compare its performance cost with the current settings."), "removed tuning has neither a reachable route nor a tool icon");
		require(Util::controls.contains("Appearance") && Util::controls.contains("Profile this feature: open its live CPU and GPU timings."), "ordinary settings and profiling icons remain without tuning");
		require(MenuUI::SettingsPage::Navigate("FeaturePage", "look"), "ordinary settings remain reachable without tuning");
		frame(drawPerformance);
		profilingBefore = ProfilingRenderer::draws;
		require(MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "profiling remains reachable without tuning");
		for (int i = 0; i < 3; ++i) frame(drawPerformance);
		require(ProfilingRenderer::draws > profilingBefore && PerformanceTuningRenderer::draws == measurementsBeforeRemoval, "preserved profiling does not invoke removed tuning");

		feature.supportsMeasurement = false;
		ProfilingRenderer::eligible = false;
		MenuUI::SettingsPage::Select("FeaturePage", "overview");
		Util::controls.clear();
		auto drawNoTuning = [&] { MenuUI::FeatureScope scope(&feature); MenuUI::SettingsPage page("Unused", {}); };
		for (int i = 0; i < 3; ++i) frame(drawNoTuning);
		require(!MenuUI::SettingsPage::Navigate("FeaturePage", "performance") && !MenuUI::SettingsPage::Navigate("FeaturePage", "profiling"), "unsupported tools cannot be opened");
		require(Util::controls.empty(), "a continuous feature page has no redundant tab bar");
		feature.supportsMeasurement = true;
		for (int i = 0; i < 3; ++i) frame(drawNoTuning);
		require(!MenuUI::SettingsPage::Navigate("FeaturePage", "performance"), "continuous pages do not inject hidden tool destinations");
		ProfilingRenderer::eligible = true;
		for (const auto* tool : { "Performance", "PerformancePresets", "Profiling", "PerformanceTuning", "PerformanceOverlay" }) {
			int bodyDraws = 0;
			require(MenuUI::SettingsPage::Select(tool, MenuUI::SettingsNavigation::PerformanceSection(tool).data()), "tool fixture selects its native content independently of remembered navigation");
			auto drawTool = [&] { FeatureListRenderer::RenderPerformancePage(tool, [&] { ++bodyDraws; }); };
			for (int i = 0; i < 3; ++i) frame(drawTool);
			require(MenuUI::SettingsPage::Selected(tool) == MenuUI::SettingsNavigation::PerformanceSection(tool) && bodyDraws > 0, "each tool opens its native content without another overview");
			for (const auto& entry : MenuUI::SettingsPage::Describe())
				if (entry["page"] == tool) {
					require(entry["tabs"].size() == 6, "Performance tools share exactly six parent tabs");
					require(entry["tabs"][1]["id"] == "presets", "Presets is the first destination after Overview");
					require(entry["tabs"][2]["id"] == "streaming" && entry["tabs"][3]["id"] == "timings", "Texture Streaming sits between Presets and Profiling");
					for (const auto& tab : entry["tabs"])
						require(tab["showTab"].get<bool>(), "all parent tabs remain visible");
				}
			for (const auto* section : { "overview", "presets", "streaming", "timings", "tuning", "overlay" }) {
				globals::menu->destination.clear();
				require(MenuUI::SettingsPage::Navigate(tool, section), "parent tab navigation is available from every tool");
				for (int i = 0; i < 3; ++i) frame(drawTool);
				if (section != MenuUI::SettingsNavigation::PerformanceSection(tool))
					require(!globals::menu->destination.empty(), "parent tab queues its native tool page");
				if (std::string_view(section) == "streaming")
					require(globals::menu->destination == "TextureStreaming", "streaming navigation targets the registered feature, not a duplicate built-in");
			}
			MenuUI::SettingsPage::Select(tool, MenuUI::SettingsNavigation::PerformanceSection(tool).data());
		}
		require(!MenuUI::SettingsPage::Navigate("PerformanceTuning", "performance") && !MenuUI::SettingsPage::Navigate("PerformanceTuning", "profiling"), "global tools cannot recursively inject internal performance tabs");
		require(MenuUI::SettingsPage::Navigate("PerformanceTuning", "quick_scan") && PerformanceTuningRenderer::requestedView == "quick_scan", "legacy scan link retains its radio selection");

		Feature streamingFeature{ "TextureStreaming", false };
		auto drawStreaming = [&] {
			FeatureListRenderer::RenderPerformancePage("Performance", [&] {
				require((ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_NoScrollbar) && ImGui::GetCursorPosX() == 0, "streaming host adds neither a second scrollbar nor indentation");
				MenuUI::FeatureScope scope(&streamingFeature);
				MenuUI::SettingsPage page("TextureStreaming", {}); }, "streaming");
		};
		MenuUI::SettingsPage::Select("Performance", "streaming");
		MenuUI::SettingsPage::Select("TextureStreaming", "quality");
		for (int i = 0; i < 3; ++i) frame(drawStreaming);
		require(MenuUI::SettingsPage::Selected("Performance") == "streaming" && MenuUI::SettingsPage::Selected("TextureStreaming") == "overview", "legacy streaming sections open the combined page below the parent tab");
		for (const auto& page : MenuUI::SettingsPage::Describe())
			if (page["page"] == "TextureStreaming")
				require(page["tabs"].size() == 1 && !page["tabs"][0]["showTab"].get<bool>(), "streaming has no nested feature tabs or overview tiles");
		require(!MenuUI::SettingsPage::Navigate("TextureStreaming", "profiling") && !MenuUI::SettingsPage::Navigate("TextureStreaming", "performance"), "hosting streaming preserves its existing profiling and measurement exclusions");
		require(MenuUI::SettingsPage::Navigate("TextureStreaming", "status") && MenuUI::SettingsPage::Navigate("TextureStreaming", "categories"), "streaming status and coverage links resolve to the combined page");
		for (int i = 0; i < 3; ++i) frame(drawStreaming);
		require(MenuUI::SettingsPage::Selected("Performance") == "streaming" && MenuUI::SettingsPage::Selected("TextureStreaming") == "overview", "streaming status retains the parent tab and single continuous view");
		require(MenuUI::SettingsPage::Navigate("Performance", "presets"), "streaming can return to the other Performance tools");
		globals::menu->destination.clear();
		for (int i = 0; i < 3; ++i) frame(drawStreaming);
		require(globals::menu->destination == "builtin:Performance Presets", "streaming routes parent navigation through the existing preset page");

		std::vector<std::string> profilingPages{ "Screenshot", "TextureStreaming" };
		for (const auto& view : Util::FeatureProfiling::views)
			profilingPages.emplace_back(view.feature);
		for (const bool enabled : { false, true }) {
			globals::profilerStorage.enabled = enabled;
			for (const auto& name : profilingPages) {
				Feature profiledFeature{ name, name != "TextureStreaming" };
				auto drawProfiledPage = [&] {
					MenuUI::FeatureScope scope(&profiledFeature);
					MenuUI::SettingsPage page("Unused", { { "settings", "Settings", "Ordinary settings" } });
				};
				MenuUI::SettingsPage::Select(name.c_str(), "overview");
				Util::controls.clear();
				for (int i = 0; i < 3; ++i) frame(drawProfiledPage);
				const bool excluded = Util::FeatureProfiling::IsExcluded(name);
				const auto* help = enabled ? "Profile this feature: open its live CPU and GPU timings." : disabledProfilingHelp;
				require(Util::controls.contains(help) != excluded, "profiling icons remain visible independently of the main switch");
				if (!excluded) {
					const auto& sections = MenuUI::navigation.at(name).sections;
					const auto profilingCard = std::ranges::find_if(sections, [](const auto& section) { return std::string_view(section.id) == "profiling"; });
					require(profilingCard != sections.end() && profilingCard->active == enabled && !profilingCard->showTab && (profilingCard->disabledReason == nullptr) == enabled, "all connected features follow the main profiling switch");
					for (const auto& page : MenuUI::SettingsPage::Describe())
						if (page["page"] == name)
							for (const auto& tab : page["tabs"])
								if (tab["id"] == "profiling")
									require(tab["enabled"] == enabled && tab["disabledReason"] == (enabled ? "" : disabledProfilingHelp), "DevBench exposes disabled tool availability and its explanation");
					click(Util::controls.at(help).GetCenter(), drawProfiledPage);
					for (int i = 0; i < 3; ++i) frame(drawProfiledPage);
					require(MenuUI::SettingsPage::Selected(name.c_str()) == (enabled ? "profiling" : "overview"), "profiling icons obey the main switch when clicked");
				}
				require(MenuUI::SettingsPage::Navigate(name.c_str(), "profiling") == (enabled && !excluded), "direct profiling navigation obeys the main switch");
				if (name == "TextureStreaming")
					require(!MenuUI::SettingsPage::Navigate(name.c_str(), "performance") && !Util::controls.contains("Tune this feature: compare its performance cost with the current settings."), "texture streaming must not expose performance tuning");
				require(MenuUI::SettingsPage::Navigate(name.c_str(), "settings"), "profiling changes must preserve ordinary settings");
			}
		}

		Feature neuralRendering{ "NeuralRendering", true };
		ImGuiID neuralTabBar = 0;
		auto drawNeuralRendering = [&] {
			ImGui::PushID("NeuralRendering");
			neuralTabBar = ImGui::GetID("##SetupTabs");
			ImGui::PopID();
			MenuUI::FeatureScope scope(&neuralRendering);
			MenuUI::SettingsPage page("Unused", { { "mode", "Mode", "NR route" } });
		};
		MenuUI::SettingsPage::Select("NeuralRendering", "overview");
		Util::controls.clear();
		for (int i = 0; i < 3; ++i) frame(drawNeuralRendering);
		require(Util::controls.contains("Profile this feature: open its live CPU and GPU timings.") && Util::controls.contains("Tune this feature: compare its performance cost with the current settings."), "NR must expose independent profiling and measurement icons together");
		require(MenuUI::SettingsPage::Navigate("NeuralRendering", "profiling"), "NR profiling tab is reachable through DevBench navigation with measurement available");
		profilingBefore = ProfilingRenderer::draws;
		const int nrMeasurementBefore = PerformanceTuningRenderer::draws;
		for (int i = 0; i < 3; ++i) frame(drawNeuralRendering);
		require(ProfilingRenderer::draws > profilingBefore && PerformanceTuningRenderer::draws == nrMeasurementBefore, "NR profiling tab draws independent controls without starting measurement");
		require(MenuUI::SettingsPage::Navigate("NeuralRendering", "performance") && MenuUI::SettingsPage::Navigate("NeuralRendering", "mode"), "NR independent profiling preserves measurement and route navigation");

		auto* featureTabs = GImGui->TabBars.GetByKey(neuralTabBar);
		require(featureTabs && featureTabs->Tabs.Size == 4, "feature top bar contains Overview, its settings tab and two tool icons");
		for (auto& tab : featureTabs->Tabs)
			require(std::string_view(ImGui::TabBarGetTabName(featureTabs, &tab)) == "Overview" ||
						std::string_view(ImGui::TabBarGetTabName(featureTabs, &tab)) == "Mode" ||
						((tab.Flags & ImGuiTabItemFlags_Button) && (tab.Flags & ImGuiTabItemFlags_Trailing)),
				"feature tools use trailing icon buttons rather than additional labelled tabs");
		for (const auto& entry : MenuUI::SettingsPage::Describe())
			if (entry["page"] == "NeuralRendering")
				for (const auto& tab : entry["tabs"])
					require(tab["showTab"] == (tab["id"] == "overview" || tab["id"] == "mode"), "DevBench distinguishes icon tools from top tabs without losing navigation");

		for (const char* previous : { "overview", "mode" })
			for (const char* tool : { "performance", "profiling" })
				for (const char* target : { "overview", "mode" }) {
					require(MenuUI::SettingsPage::Navigate("NeuralRendering", previous), "feature settings can precede an icon tool");
					for (int settle = 0; settle < 3; ++settle) frame(drawNeuralRendering);
					require(MenuUI::SettingsPage::Navigate("NeuralRendering", tool), "DevBench can still open icon tools");
					for (int settle = 0; settle < 3; ++settle) frame(drawNeuralRendering);
					require(MenuUI::SettingsPage::Selected("NeuralRendering") == tool, "retained ImGui top selection cannot replace an icon tool");
					const char* help = std::string_view(target) == "overview" ? "Start here. Choose a card to open its settings." : "NR route";
					click(Util::controls.at(help).GetCenter(), drawNeuralRendering);
					for (int settle = 0; settle < 3; ++settle) frame(drawNeuralRendering);
					require(MenuUI::SettingsPage::Selected("NeuralRendering") == target, "top tabs leave icon tools even when ImGui already retains the clicked tab");
					require(MenuUI::SettingsPage::Navigate("NeuralRendering", tool), "retained-tab right-click fixture opens an icon tool");
					for (int settle = 0; settle < 3; ++settle) frame(drawNeuralRendering);
					click(Util::controls.at(help).GetCenter(), drawNeuralRendering, 1);
					for (int settle = 0; settle < 3; ++settle) frame(drawNeuralRendering);
					require(MenuUI::SettingsPage::Selected("NeuralRendering") == target, "right-clicks leave icon tools even when ImGui already retains the clicked tab");
				}

		Feature toolNavigation{ "FeaturePage", true };
		ImGuiID toolNavigationBar = 0;
		bool allowTopNavigation = true, showRouteTab = true;
		float toolPanelWidth = 850;
		auto drawToolNavigation = [&] {
			ImGui::BeginChild("ToolNavigation", { toolPanelWidth, 600 });
			{
				ImGui::PushID("FeaturePage");
				toolNavigationBar = ImGui::GetID("##SetupTabs");
				ImGui::PopID();
				MenuUI::FeatureScope scope(&toolNavigation);
				MenuUI::SettingsPage page("Unused", { { "route", "Choose the rendering route", "Navigation route", {}, showRouteTab }, { "look", "Adjust the rendering appearance", "Navigation appearance" }, { "advanced", "Configure additional rendering options", "Navigation options" } }, "Your setup", "", [&](std::string_view target) {
					return allowTopNavigation || target == "overview" || target == "performance" || target == "profiling";
				});
			}
			ImGui::EndChild();
		};
		for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
		for (const char* tool : { "performance", "profiling" }) {
			require(MenuUI::SettingsPage::Navigate("FeaturePage", "overview"), "overflow fixture starts at Overview");
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Navigate("FeaturePage", tool), "overflow fixture opens an icon tool");
			toolPanelWidth = 210;
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			auto* bar = GImGui->TabBars.GetByKey(toolNavigationBar);
			require(bar && !bar->ScrollButtonEnabled, "narrow feature pages fit their tabs without overflow arrows");
			click(Util::controls.at("Navigation route").GetCenter(), drawToolNavigation);
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Selected("FeaturePage") == "route", "fitted tabs leave tool views and select ordinary settings");
			toolPanelWidth = 850;
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Navigate("FeaturePage", tool), "right-click fixture opens an icon tool");
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			click(Util::controls.at("Navigation appearance").GetCenter(), drawToolNavigation, 1);
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Selected("FeaturePage") == "look", "right-click selection leaves icon tools");

			require(MenuUI::SettingsPage::Navigate("FeaturePage", tool), "guard fixture opens an icon tool");
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			allowTopNavigation = false;
			click(Util::controls.at("Navigation route").GetCenter(), drawToolNavigation);
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Selected("FeaturePage") == tool, "top-tab selection cannot bypass a guard while an icon tool is open");
			allowTopNavigation = true;
			click(Util::controls.at("Navigation route").GetCenter(), drawToolNavigation);
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Selected("FeaturePage") == "route", "a released guard restores top-tab navigation");
			require(MenuUI::SettingsPage::Navigate("FeaturePage", tool), "visibility fixture opens an icon tool");
			showRouteTab = false;
			for (int settle = 0; settle < 4; ++settle) frame(drawToolNavigation);
			require(MenuUI::SettingsPage::Selected("FeaturePage") == tool, "automatic replacement of a hidden retained tab cannot leave an icon tool");
			showRouteTab = true;
			for (int settle = 0; settle < 3; ++settle) frame(drawToolNavigation);
		}

		for (const float font : { 13.0f, 21.0f }) {
			for (const float panelWidth : { 210.0f, 420.0f }) {
				toolPanelWidth = panelWidth;
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					drawToolNavigation();
					ImGui::PopFont();
				};
				require(MenuUI::SettingsPage::Navigate("FeaturePage", "overview"), "pinned tab fixture starts at Overview");
				for (int settle = 0; settle < 8; ++settle) frame(draw);
				const auto original = Util::controls.at("Start here. Choose a card to open its settings.");
				for (const char* section : { "route", "look", "advanced", "performance", "profiling" }) {
					require(MenuUI::SettingsPage::Navigate("FeaturePage", section), "pinned tab fixture selects settings and tools");
					for (int settle = 0; settle < 8; ++settle) frame(draw);
					const auto overview = Util::controls.at("Start here. Choose a card to open its settings.");
					const auto* bar = GImGui->TabBars.GetByKey(toolNavigationBar);
					require(bar && !bar->ScrollButtonEnabled && bar->ScrollingAnim == 0, "fitted tabs do not scroll horizontally");
					require(std::abs(original.Min.x - overview.Min.x) < .1f && std::abs(original.Max.x - overview.Max.x) < .1f && std::abs(original.Min.y - overview.Min.y) < .1f, "Overview does not move when selecting settings or tool icons");
					require(overview.Min.x >= bar->BarRect.Min.x && overview.Max.x <= bar->ScrollingRectMinX, "Overview remains inside its allocated area");
					click(overview.GetCenter(), draw);
					for (int settle = 0; settle < 3; ++settle) frame(draw);
					require(MenuUI::SettingsPage::Selected("FeaturePage") == "overview", "pinned Overview returns from settings and icon tools on narrow panels");
				}
			}
		}

		ProfilingRenderer::inspect = PerformanceTuningRenderer::inspect = [] { ImGui::Dummy({ 0, 1000 }); };
		for (const float font : { 13.0f, 21.0f })
			for (const float panelWidth : { 850.0f, 420.0f }) {
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					ImGui::BeginChild("CompleteNR", { panelWidth, 600 });
					{
						MenuUI::FeatureScope scope(&neuralRendering);
						DrawUiReviewPage("NeuralRendering", false);
					}
					ImGui::EndChild();
					ImGui::PopFont();
				};
				MenuUI::SettingsPage::Select("NeuralRendering", "overview");
				for (int settle = 0; settle < 3; ++settle) frame(draw);
				const auto first = Util::controls.at("Where NR runs");
				const auto last = Util::controls.at("Optional: distance, focus and edges");
				const auto measurement = Util::controls.at("Tune this feature: compare its performance cost with the current settings.");
				const auto profiling = Util::controls.at("Profile this feature: open its live CPU and GPU timings.");
				require(measurement.Max.y < first.Min.y && profiling.Max.y < last.Min.y, "NR tool icons stay above the setup cards");
				require(std::abs(measurement.Min.y - profiling.Min.y) < 1 && std::abs(measurement.GetHeight() - profiling.GetHeight()) < 1, "tool icons share the tab row and height");
				require(measurement.Max.x <= profiling.Min.x, "NR profiling and measurement icons do not overlap");
				for (const char* help : { "Tune this feature: compare its performance cost with the current settings.", "Profile this feature: open its live CPU and GPU timings." }) {
					MenuUI::SettingsPage::Select("NeuralRendering", "overview");
					for (int settle = 0; settle < 3; ++settle) frame(draw);
					require(Viewport::Scroll("NeuralRendering", "overview", 1), "NR content can scroll while tool icons remain pinned");
					frame(draw);
					frame(draw);
					click(Util::controls.at(help).GetCenter(), draw);
					frame(draw);
					frame(draw);
					const bool profilingCard = std::string_view(help).starts_with("Profile this");
					require(MenuUI::SettingsPage::Selected("NeuralRendering") == (profilingCard ? "profiling" : "performance"), "each NR tool icon opens its own section");
					const auto back = Util::controls.at("Start here. Choose a card to open its settings.");
					require(Viewport::Scroll("NeuralRendering", profilingCard ? "profiling" : "performance", 1), "NR tool body scrolls beneath the pinned tabs");
					frame(draw);
					frame(draw);
					const auto fixedBack = Util::controls.at("Start here. Choose a card to open its settings.");
					require(std::abs(back.Min.y - fixedBack.Min.y) < 1 && fixedBack.Max.y < 600, "NR tool Overview tab remains fixed and visible after scrolling");
					click(fixedBack.GetCenter(), draw);
					frame(draw);
					frame(draw);
					if (MenuUI::SettingsPage::Selected("NeuralRendering") != "overview")
						throw std::runtime_error(std::format("NR tool Overview tab failed: font {}, width {}, selected {}, bounds ({}, {})-({}, {}), hovered {}", font, panelWidth, MenuUI::SettingsPage::Selected("NeuralRendering"), fixedBack.Min.x, fixedBack.Min.y, fixedBack.Max.x, fixedBack.Max.y, GImGui->HoveredWindow ? GImGui->HoveredWindow->Name : "none"));
				}
			}

		ProfilingRenderer::inspect = PerformanceTuningRenderer::inspect = nullptr;

		bool draft = true;
		auto drawGuarded = [&] {
			MenuUI::SettingsPage page("CompanionDraft", { { "profiles", "Profiles", "Edit profiles" }, { "commands", "Commands", "Edit commands" } }, "Your setup", "Choose an editor", [&](std::string_view target) { return !draft || target != "commands"; });
		};
		frame(drawGuarded);
		require(MenuUI::SettingsPage::Select("CompanionDraft", "profiles"), "draft editor remains reachable");
		frame(drawGuarded);
		frame(drawGuarded);
		require(!MenuUI::SettingsPage::Navigate("CompanionDraft", "commands"), "DevBench cannot bypass unsaved draft protection");
		click(Util::controls.at("Edit commands").GetCenter(), drawGuarded);
		frame(drawGuarded);
		frame(drawGuarded);
		require(MenuUI::SettingsPage::Selected("CompanionDraft") == "profiles", "tab click cannot hide another editor's draft");
		require(MenuUI::SettingsPage::Select("CompanionDraft", "overview"), "overview remains reachable with draft");
		frame(drawGuarded);
		frame(drawGuarded);
		click(Util::controls.at("Edit commands").GetCenter(), drawGuarded);
		frame(drawGuarded);
		require(MenuUI::SettingsPage::Selected("CompanionDraft") == "overview", "card cannot bypass unsaved draft protection");
		draft = false;
		require(MenuUI::SettingsPage::Navigate("CompanionDraft", "commands"), "saving or discarding releases navigation");
		frame(drawGuarded);
		frame(drawGuarded);
		require(MenuUI::SettingsPage::Selected("CompanionDraft") == "commands", "accepted navigation opens the requested editor");

		ImGuiID firstTabId = 0, secondTabId = 0;
		float firstScroll = 0, secondScroll = 0;
		bool scrollFirst = true;
		auto drawIsolation = [&] {
			MenuUI::SettingsPage page("Isolation", { { "first", "First", "First controls" }, { "second", "Second", "Second controls" } });
			if (page.Is("first")) {
				firstTabId = ImGui::GetID("Shared label");
				firstScroll = ImGui::GetScrollY();
				ImGui::Dummy({ 10, 1800 });
				if (scrollFirst)
					ImGui::SetScrollY(350);
			}
			if (page.Is("second")) {
				secondTabId = ImGui::GetID("Shared label");
				secondScroll = ImGui::GetScrollY();
				ImGui::Dummy({ 10, 1800 });
			}
		};
		frame(drawIsolation);
		MenuUI::SettingsPage::Navigate("Isolation", "first");
		for (int i = 0; i < 4; ++i) frame(drawIsolation);
		require(firstScroll == 350, "first tab can scroll");
		scrollFirst = false;
		MenuUI::SettingsPage::Navigate("Isolation", "second");
		for (int i = 0; i < 3; ++i) frame(drawIsolation);
		require(firstTabId != secondTabId && secondScroll == 0, "tabs isolate widget IDs and scroll position");
		MenuUI::SettingsPage::Navigate("Isolation", "first");
		for (int i = 0; i < 3; ++i) frame(drawIsolation);
		require(firstScroll == 350, "returning to tab preserves its own scroll position");

		for (const float font : { 13.0f, 21.0f }) {
			for (const float panelWidth : { 850.0f, 420.0f }) {
				float value = .75f, controlY = 0, contentWidth = 0;
				bool overflow = true;
				ImRect viewportBounds;
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					ImGui::BeginChild("PinnedPage", { panelWidth, 600 });
					{
						MenuUI::SettingsPage page("PinnedPage", { { "selection", "Selection", "Choose where the enhancement appears and adjust its strength." } });
						if (page.Is("selection")) {
							viewportBounds = ImGui::GetCurrentWindow()->InnerClipRect;
							controlY = ImGui::GetCursorScreenPos().y;
							contentWidth = ImGui::GetContentRegionAvail().x;
							Util::Widgets::SliderFloat("Strength", &value, 0, 1);
							if (overflow)
								ImGui::Dummy({ 0, 1800 });
							require(ImGui::GetCurrentWindow()->ParentWindow->Scroll.y == 0, "the tab bar never inherits the content scroll offset");
						}
					}
					ImGui::EndChild();
					ImGui::PopFont();
				};
				MenuUI::SettingsPage::Select("PinnedPage", "selection");
				for (int settle = 0; settle < 3; ++settle) frame(draw);
				require(Viewport::Scroll("PinnedPage", "selection", 0), "detail content accepts a top scroll");
				frame(draw);
				frame(draw);
				const auto back = Util::controls.at("Start here. Choose a card to open its settings.");
				const float topControlY = controlY;
				require(back.Min.y >= 8 && back.Max.y < viewportBounds.Min.y, "Overview stays above the independently clipped controls");
				require(viewportBounds.Min.y - back.Max.y <= ImGui::GetStyle().ItemSpacing.y + 1, "the controls viewport starts directly below the tabs without a repeated section header");
				require(topControlY - viewportBounds.Min.y <= ImGui::GetStyle().WindowPadding.y + 1, "section controls start at the top of the viewport without repeated summary, title or guidance");
				io.AddMousePosEvent(viewportBounds.GetCenter().x, viewportBounds.GetCenter().y);
				frame(draw);
				io.AddMouseWheelEvent(0, -4);
				frame(draw);
				frame(draw);
				require(Viewport::Describe(true)["scrollY"].get<float>() > 0 && controlY < topControlY, "mouse wheel scrolls the settings below the pinned tabs");
				require(Viewport::Scroll("PinnedPage", "selection", 1), "detail content accepts a bottom scroll");
				frame(draw);
				frame(draw);
				const auto scrolledBack = Util::controls.at("Start here. Choose a card to open its settings.");
				require(std::abs(back.Min.x - scrolledBack.Min.x) < .1f && std::abs(back.Min.y - scrolledBack.Min.y) < .1f && std::abs(back.Max.x - scrolledBack.Max.x) < .1f && std::abs(back.Max.y - scrolledBack.Max.y) < .1f, "Overview tab remains fixed at the bottom of a long detail page");
				const auto scrolled = Viewport::Describe(true);
				require(scrolled["scrollMaxY"].get<float>() > 0 && std::abs(scrolled["scrollY"].get<float>() - scrolled["scrollMaxY"].get<float>()) < 1, "DevBench still targets the scrolling settings body");
				const float overflowingWidth = contentWidth;
				overflow = false;
				for (int settle = 0; settle < 3; ++settle) {
					frame(draw);
					require(std::abs(contentWidth - overflowingWidth) < .1f, "hiding conditional settings cannot widen and reflow the content");
				}
				const auto shortBack = Util::controls.at("Start here. Choose a card to open its settings.");
				require(std::abs(back.Min.x - shortBack.Min.x) < .1f && std::abs(back.Min.y - shortBack.Min.y) < .1f, "pinned tabs do not move when controls no longer need a scrollbar");
				overflow = true;
				for (int settle = 0; settle < 3; ++settle) {
					frame(draw);
					require(std::abs(contentWidth - overflowingWidth) < .1f, "showing conditional settings cannot narrow and reflow the content");
				}
				require(Viewport::Scroll("PinnedPage", "selection", 1), "dynamic detail content can scroll after it grows again");
				frame(draw);
				frame(draw);
				click(scrolledBack.GetCenter(), draw);
				frame(draw);
				frame(draw);
				require(MenuUI::SettingsPage::Selected("PinnedPage") == "overview" && value == .75f, "pinned Overview tab works after scrolling and preserves settings");
			}
		}

		VolumetricLighting lighting;
		lighting.name = "VolumetricLighting";
		{
			int inspected = 0;
			PerformanceTuningRenderer::inspect = [&] {
				++inspected;
				// A callback may capture settings on another thread; it must not wait for this UI call.
				const bool unlocked = std::async(std::launch::async, [&] {
					if (!lighting.settingsMutex.try_lock())
						return false;
					lighting.settingsMutex.unlock();
					return true;
				}).get();
				require(unlocked, "performance callbacks must run outside the feature settings lock");
			};
			auto drawLighting = [&] {
				MenuUI::FeatureScope scope(&lighting);
				lighting.DrawSettings();
			};
			frame(drawLighting);
			require(MenuUI::SettingsPage::Navigate("VolumetricLighting", "performance"), "lighting performance tab remains reachable");
			for (int i = 0; i < 3; ++i) frame(drawLighting);
			require(inspected > 0 && lighting.sanitizations > 0, "lighting keeps validation and performance controls");
		}
		PerformanceTuningRenderer::inspect = {};
		{
			Feature scopedFeature{ "Skylighting" }, other{ "Unrelated" };
			require(MenuUI::GetFeatureMutationBlockReason(nullptr), "missing scopedFeature cannot expose a writable master switch");
			for (bool* unavailable : { &globals::state->blocked, &globals::state->startupDisabled, &PerformanceTuningRenderer::measuring, &PerformanceTuningRenderer::sceneControlled }) {
				*unavailable = true;
				require(MenuUI::GetFeatureMutationBlockReason(&scopedFeature) && !MenuUI::InvokeFeatureSettingsAction(MenuUI::GlobalSettingsAction::Load, &scopedFeature), "master switches and scoped persistence share every ownership guard");
				*unavailable = false;
			}
			globals::state->startupDisabled = true;
			require(!MenuUI::GetFeatureMutationBlockReason(&scopedFeature, false), "loaded hosted controls ignore pending startup changes");
			for (bool* unavailable : { &globals::state->blocked, &PerformanceTuningRenderer::measuring, &PerformanceTuningRenderer::sceneControlled }) {
				*unavailable = true;
				require(MenuUI::GetFeatureMutationBlockReason(&scopedFeature, false), "hosted controls retain global, measurement and scene ownership guards");
				*unavailable = false;
			}
			globals::state->startupDisabled = false;
			scopedFeature.loaded = false;
			require(MenuUI::GetFeatureMutationBlockReason(&scopedFeature), "unloaded scopedFeature cannot expose a writable master switch");
			require(MenuUI::GetFeatureMutationBlockReason(&scopedFeature, false), "unloaded hosted controls cannot bypass session availability");
			scopedFeature.loaded = true;
			scopedFeature.supportsMeasurement = scopedFeature.hasSettings = false;
			require(!MenuUI::GetFeatureMutationBlockReason(&scopedFeature) && MenuUI::GetFeatureSettingsActionBlockReason(&scopedFeature, MenuUI::GlobalSettingsAction::Load), "runtime-only master switches do not require profiling or persistent settings support");
			scopedFeature.supportsMeasurement = scopedFeature.hasSettings = true;
			scopedFeature.settings = { { "Enabled", false }, { "value", 7 } };
			other.settings = { { "value", 99 } };
			globals::menu->savedFeatures[scopedFeature.name] = { { "Enabled", true }, { "value", 2 } };
			using Action = MenuUI::GlobalSettingsAction;
			require(MenuUI::InvokeFeatureSettingsAction(Action::Save, &scopedFeature) && globals::state->savedFeature == &scopedFeature, "scopedFeature Save invokes scoped persistence");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &scopedFeature) && scopedFeature.settings["value"] == 2 && other.settings["value"] == 99, "scopedFeature Load changes only the selected scopedFeature");
			scopedFeature.settings["value"] = 8;
			scopedFeature.loadFailures = 1;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::Load, &scopedFeature) && scopedFeature.settings["value"] == 8, "failed native load rolls back the complete scopedFeature settings");
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &scopedFeature) && scopedFeature.settings == nlohmann::json({ { "Enabled", true } }) && other.settings["value"] == 99, "scopedFeature defaults preserve unrelated pending values");
			globals::state->blocked = true;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::Load, &scopedFeature), "scopedFeature actions retain save/load availability guards");
			globals::state->blocked = false;
			Feature vr{ "VR" }, reverseZ{ "Reverse Z" };
			const auto previousFeatures = Feature::features;
			Feature::features = { &vr, &reverseZ, &other };
			vr.settings = { { "value", 5 } };
			reverseZ.settings = { { "EnableReverseZBuffer", true } };
			globals::menu->savedFeatures["VR"] = { { "value", 2 } };
			globals::menu->savedFeatures["Reverse Z"] = { { "EnableReverseZBuffer", false } };
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &vr) && vr.settings["value"] == 2 &&
						reverseZ.settings["EnableReverseZBuffer"] == false && other.settings["value"] == 99,
				"VR Load saved restores its embedded Reverse Z setting and preserves other features");
			vr.settings["value"] = 5;
			reverseZ.settings["EnableReverseZBuffer"] = true;
			reverseZ.loadFailures = 1;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::Load, &vr) && vr.settings["value"] == 5 &&
						reverseZ.settings["EnableReverseZBuffer"] == true,
				"a failing embedded loader restores both VR page sections");
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &vr) && vr.settings == json({ { "Enabled", true } }) &&
						reverseZ.settings == json({ { "Enabled", true } }) && other.settings["value"] == 99,
				"VR defaults include embedded settings without resetting unrelated features");
			Feature::features = previousFeatures;
			globals::menu->savedFeatures.clear();
			globals::state->savedFeature = nullptr;
		}

		{
			using Action = MenuUI::GlobalSettingsAction;
			Feature vr{ "VR" }, reverseZ{ "Reverse Z" }, upscaling{ "Upscaling" }, gi{ "Screen Space GI" }, shadows{ "Screen Space Shadows" };
			const auto previousFeatures = Feature::features;
			Feature::features = { &vr, &reverseZ, &upscaling, &gi, &shadows };
			upscaling.settings = { { "foveatedCenterArea", .4 }, { "foveatedMaskSetup", { { "confirmed", false } } }, { "qualityMode", 4 }, { "sharpnessDLSS", .8 } };
			gi.settings = { { "EnableFoveated", false }, { "ExperimentalOCUEffectFoveation", false }, { "NumSteps", 16 } };
			shadows.settings = { { "EnableFoveated", 0 }, { "SampleCount", 64 } };
			for (auto* savedFeature : Feature::features)
				globals::menu->savedFeatures[savedFeature->name] = savedFeature->settings;
			globals::menu->savedFeatures["Upscaling"] = { { "foveatedCenterArea", .7 }, { "foveatedMaskSetup", { { "confirmed", true } } }, { "qualityMode", 2 }, { "sharpnessDLSS", .2 } };
			globals::menu->savedFeatures["Screen Space GI"] = { { "EnableFoveated", true }, { "ExperimentalOCUEffectFoveation", true }, { "NumSteps", 8 } };
			globals::menu->savedFeatures["Screen Space Shadows"] = { { "EnableFoveated", 1 }, { "SampleCount", 32 } };
			globals::state->disabledFeatures[gi.GetShortName()] = true;
			globals::state->disabledFeatures[shadows.GetShortName()] = true;
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &vr) && upscaling.settings["foveatedCenterArea"] == .7 &&
						upscaling.settings["foveatedMaskSetup"]["confirmed"] == true && upscaling.settings["qualityMode"] == 4 && upscaling.settings["sharpnessDLSS"] == .8 &&
						gi.settings["EnableFoveated"] == true && gi.settings["ExperimentalOCUEffectFoveation"] == true && gi.settings["NumSteps"] == 16 && shadows.settings["EnableFoveated"] == 1 && shadows.settings["SampleCount"] == 64,
				"VR Load restores the complete fitted mask and hosted FOV switches while preserving performance and appearance");
			const auto before = upscaling.settings;
			shadows.loadFailures = 1;
			globals::menu->savedFeatures["Upscaling"]["foveatedCenterArea"] = .5;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::Load, &vr) && upscaling.settings == before && gi.settings["EnableFoveated"] == true,
				"A failing hosted effect load rolls the fitted mask and preceding FOV owners back atomically");
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &vr) && !upscaling.settings.contains("foveatedCenterArea") &&
						!upscaling.settings.contains("foveatedMaskSetup") && upscaling.settings["qualityMode"] == 4 && upscaling.settings["sharpnessDLSS"] == .8 &&
						!gi.settings.contains("EnableFoveated") && !gi.settings.contains("ExperimentalOCUEffectFoveation") && gi.settings["NumSteps"] == 16 && shadows.settings["SampleCount"] == 64 &&
						upscaling.defaultsApplied == 0 && gi.defaultsApplied == 0 && shadows.defaultsApplied == 0,
				"VR Defaults uses native omitted-field defaults without temporarily resetting renderers or effect quality presets");
			globals::menu->savedFeatures.erase("Upscaling");
			globals::menu->savedFeatures.erase("Screen Space GI");
			globals::menu->savedFeatures.erase("Screen Space Shadows");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &vr) && upscaling.settings["qualityMode"] == 4 && gi.settings["NumSteps"] == 16,
				"Older VR saves without hosted FOV sections restore their defaults without altering unrelated choices");
			require(globals::state->IsFeatureDisabled(gi.GetShortName()) && globals::state->IsFeatureDisabled(shadows.GetShortName()),
				"VR actions must retain pending effect startup choices while restoring their hosted FOV preferences");
			globals::state->disabledFeatures.erase(gi.GetShortName());
			globals::state->disabledFeatures.erase(shadows.GetShortName());
			Feature::features = previousFeatures;
			globals::menu->savedFeatures.clear();
		}

		{
			using Action = MenuUI::GlobalSettingsAction;
			Feature visuals{ "Visuals" }, horizon{ "Water Horizon" }, other{ "Other" };
			horizon.defaults = { { "Enabled", false }, { "HazeDegrees", 0.0f } };
			const auto previousFeatures = Feature::features;
			Feature::features = { &visuals, &horizon, &other };
			visuals.settings = { { "enabled", true } };
			horizon.settings = { { "Enabled", false }, { "HazeDegrees", 2.5f } };
			other.settings = { { "value", 99 } };
			json saved{ { "Visuals", visuals.settings }, { "Water Horizon", { { "Enabled", true } } } };
			const json current{ { "Visuals", visuals.settings }, { "Water Horizon", horizon.settings } };
			require(!FeatureSettingsScope::MenuSettingsEqual(saved, current, "Visuals"), "Visuals tracks horizon edits");
			FeatureSettingsScope::Copy(saved, current, "Visuals");
			require(saved["Water Horizon"]["Enabled"] == false && saved["Water Horizon"]["HazeDegrees"] == 2.5f &&
						FeatureSettingsScope::MenuSettingsEqual(saved, current, "Visuals"),
				"Visuals saves the shared horizon switch and haze");
			globals::menu->savedFeatures["Visuals"] = visuals.settings;
			globals::menu->savedFeatures["Water Horizon"] = { { "Enabled", true }, { "HazeDegrees", 1.0f } };
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals) && horizon.settings["Enabled"] == true && horizon.settings["HazeDegrees"] == 1.0f &&
						other.settings["value"] == 99,
				"Visuals reloads horizon and haze without changing other owners");
			globals::state->disabledFeatures[horizon.GetShortName()] = true;
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &visuals) && horizon.settings == horizon.defaults &&
						globals::state->IsFeatureDisabled(horizon.GetShortName()) && other.settings["value"] == 99,
				"Visuals resets the loaded horizon to off without changing a pending startup choice or unrelated settings");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals) && horizon.settings["Enabled"] == true && horizon.settings["HazeDegrees"] == 1.0f,
				"A pending startup disable does not block reloading the currently loaded horizon");
			globals::state->blocked = true;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &visuals) && horizon.settings["Enabled"] == true,
				"Pending startup changes do not bypass settings transaction guards");
			globals::state->blocked = false;
			horizon.loaded = false;
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &visuals) && horizon.settings["Enabled"] == true,
				"Visuals defaults preserve settings for a horizon which is not loaded this session");
			horizon.loaded = true;
			globals::state->disabledFeatures.erase(horizon.GetShortName());
			globals::menu->savedFeatures.erase("Water Horizon");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals), "Older Visuals settings load without a horizon section");
			Feature::features = previousFeatures;
			globals::menu->savedFeatures.clear();
			globals::state->savedFeature = nullptr;
		}

		{
			using Action = MenuUI::GlobalSettingsAction;
			Feature visuals{ "Visuals" }, water{ "Unified Water" }, other{ "Other" };
			const auto previousFeatures = Feature::features;
			Feature::features = { &visuals, &water, &other };
			visuals.settings = { { "enabled", true } };
			water.settings = { { "UseOptimisedMeshes", false }, { "SurfaceVisibilityModelVersion", 12 }, { "ShallowWaterStrength", 0.7 }, { "ShallowSurfaceDepthRangeUnits", 512 } };
			other.settings = { { "value", 99 } };
			const json current{ { "Visuals", visuals.settings }, { "Unified Water", water.settings } };
			json saved{ { "Visuals", { { "enabled", false } } }, { "Unified Water", { { "UseOptimisedMeshes", true }, { "SurfaceVisibilityModelVersion", 12 }, { "ShallowWaterStrength", 0.2 }, { "ShallowSurfaceDepthRangeUnits", 256 } } } };
			require(!FeatureSettingsScope::MenuSettingsEqual(saved, current, "Visuals"), "Visuals tracks hosted water appearance edits");
			FeatureSettingsScope::Copy(saved, current, "Visuals");
			require(saved["Unified Water"]["UseOptimisedMeshes"] == true && saved["Unified Water"]["ShallowSurfaceDepthRangeUnits"] == 512 &&
						FeatureSettingsScope::MenuSettingsEqual(saved, current, "Visuals"),
				"Visuals save copies appearance without saving pending mesh changes");
			globals::menu->savedFeatures["Visuals"] = { { "enabled", false } };
			globals::menu->savedFeatures["Unified Water"] = { { "UseOptimisedMeshes", true }, { "SurfaceVisibilityModelVersion", 12 }, { "ShallowWaterStrength", 0.2 }, { "ShallowSurfaceDepthRangeUnits", 256 } };
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals) && water.settings["UseOptimisedMeshes"] == false &&
						water.settings["ShallowSurfaceDepthRangeUnits"] == 256 && other.settings["value"] == 99,
				"Visuals load preserves mesh choices and other features");
			visuals.settings["enabled"] = true;
			water.settings["ShallowWaterStrength"] = 0.7;
			water.loadFailures = 1;
			require(!MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals) && visuals.settings["enabled"] == true &&
						water.settings["ShallowWaterStrength"] == 0.7 && water.settings["UseOptimisedMeshes"] == false,
				"Failed hosted water load restores both feature sections");
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &visuals) && water.settings["UseOptimisedMeshes"] == false &&
						!water.settings.contains("ShallowWaterStrength") && other.settings["value"] == 99,
				"Visuals defaults reset appearance without resetting meshes");
			water.settings = current.at("Unified Water");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &water) && water.settings["UseOptimisedMeshes"] == true &&
						water.settings["ShallowSurfaceDepthRangeUnits"] == 512 && water.settings["ShallowWaterStrength"] == 0.7,
				"Unified Water load restores only its mesh choice");
			require(MenuUI::InvokeFeatureSettingsAction(Action::RestoreDefaults, &water) && !water.settings.contains("UseOptimisedMeshes") &&
						water.settings["ShallowSurfaceDepthRangeUnits"] == 512 && water.settings["ShallowWaterStrength"] == 0.7,
				"Unified Water defaults preserve the hidden appearance values");
			water.settings = current.at("Unified Water");
			saved["Unified Water"]["ShallowSurfaceDepthRangeUnits"] = 256;
			const auto savedSurface = saved.at("Unified Water");
			FeatureSettingsScope::Copy(saved, current, "Unified Water");
			require(saved["Unified Water"]["UseOptimisedMeshes"] == false && saved["Unified Water"]["ShallowSurfaceDepthRangeUnits"] == savedSurface["ShallowSurfaceDepthRangeUnits"],
				"Unified Water save does not capture pending appearance edits");
			globals::menu->savedFeatures.erase("Unified Water");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Load, &visuals) && water.settings["UseOptimisedMeshes"] == false &&
						!water.settings.contains("ShallowWaterStrength"),
				"Older saved profiles without a water section restore appearance defaults and preserve meshes");
			Feature::features = previousFeatures;
			globals::menu->savedFeatures.clear();
		}

		{
			for (const float labelScale : { 1.0f, 1.4f, 2.0f }) {
				bool checked = true;
				float squareHeight = 0;
				ImRect hit;
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), ImGui::GetDefaultFont()->LegacySize * labelScale);
					auto* list = ImGui::GetWindowDrawList();
					const int firstVertex = list->VtxBuffer.Size;
					ImGui::PushStyleColor(ImGuiCol_NavCursor, { .1f, .2f, .3f, 1 });
					Util::Widgets::Checkbox("Uniform square with a larger label", &checked);
					hit = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
					if (checked) {
						const auto fill = ImGui::GetColorU32(ImGuiCol_CheckMark);
						float top = FLT_MAX, bottom = -FLT_MAX;
						for (int i = firstVertex; i < list->VtxBuffer.Size; ++i) {
							const auto& vertex = list->VtxBuffer[i];
							if (vertex.col == fill) {
								top = std::min(top, vertex.pos.y);
								bottom = std::max(bottom, vertex.pos.y);
							}
						}
						squareHeight = bottom - top;
					}
					ImGui::PopStyleColor();
					ImGui::PopFont();
				};
				frame(draw);
				frame(draw);
				require(std::abs(squareHeight - Util::Widgets::CheckboxSize()) < 1, "checkbox squares keep their shared size when label fonts grow");
				click({ hit.Max.x - 2, hit.GetCenter().y }, draw);
				require(!checked, "the full checkbox label remains clickable at each font role");
				key(ImGuiKey_Tab, draw);
				key(ImGuiKey_Space, draw);
				require(checked, "keyboard activation remains available for every checkbox label size");
			}
		}

		{
			float first = .5f, second = .75f;
			ImRect firstNumber, secondNumber, headerToggle, detailToggle;
			int commits = 0;
			bool checked = true;
			auto form = [&] {
				Util::Widgets::Checkbox("Enabled", &checked);
				headerToggle = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				const Util::Widgets::ControlLayout layout;
				Util::Widgets::Checkbox("Detail checkbox", &checked);
				detailToggle = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				Util::Widgets::SliderFloat("Short", &first, 0, 1, "%.2f");
				commits += ImGui::IsItemDeactivatedAfterEdit() ? 1 : 0;
				firstNumber = Util::controls.at("Click to open the number pad.");
				Util::Widgets::SliderFloat("A longer label", &second, 0, 1, "%.2f");
				secondNumber = Util::controls.at("Click to open the number pad.");
			};
			globals::features::vr.headset = true;
			frame(form);
			frame(form);
			require(std::abs(headerToggle.GetHeight() - detailToggle.GetHeight()) < 1, "header and detail square toggles have identical sizes");
			require(std::abs(firstNumber.Min.x - secondNumber.Min.x) < 1 && std::abs(firstNumber.Max.x - secondNumber.Max.x) < 1, "detail values align independently of label lengths");
			require(firstNumber.GetHeight() >= ImGui::GetFontSize() * 1.95f && firstNumber.GetWidth() >= ImGui::GetFontSize() * 5, "compact numeric entry retains a padded HMD target and full value-column width");
			const ImVec2 paddedCorner{ firstNumber.Min.x + 2, firstNumber.Min.y + 2 };
			click(paddedCorner, form);
			frame(form);
			require(!GImGui->OpenPopupStack.empty(), "the padded numeric target opens the headset keypad");
			const auto digit = Util::controls.at("Add this digit.");
			const auto apply = Util::controls.at("Use this value.");
			const auto cancel = Util::controls.at("Keep the previous value.");
			require(digit.GetHeight() == digit.GetWidth() && apply.GetHeight() > 0 && apply.GetHeight() < digit.GetHeight() && cancel.GetHeight() == apply.GetHeight(), "compact keypad keeps square digits and matching action heights");
			click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), form);
			click(Util::controls.at("Add this digit.").GetCenter(), form);
			click(Util::controls.at("Use this value.").GetCenter(), form);
			require(first == 0 && second == .75f && commits == 1, "form keypad commits only its setting and publishes release once");
			globals::features::vr.headset = false;
			int preset = 0;
			const char* options[]{ "Natural", "Strong" };
			auto combo = [&] {
				const Util::Widgets::ControlLayout layout;
				Util::Widgets::Combo("Preset", &preset, options, 2);
			};
			frame(combo);
			frame(combo);
			const auto comboBounds = Util::controls.at("Choose Preset.");
			click({ comboBounds.Max.x - 10, comboBounds.GetCenter().y }, combo);
			frame(combo);
			frame(combo);
			const auto option = Util::controls.at("Select Strong for Preset.");
			require(option.GetHeight() >= firstNumber.GetHeight(), "dropdown choices have full-height HMD targets");
			click(option.GetCenter(), combo);
			require(preset == 1, "large dropdown selection changes the original setting");
		}
		{
			std::array<bool, 10> enabled{};
			const std::array<MenuUI::ToggleChoice, 5> first{ { { "Humans", &enabled[0], "a0" }, { "Other humanoids", &enabled[1], "a1" }, { "Creatures", &enabled[2], "a2" }, { "Animals", &enabled[3], "a3" }, { "Other", &enabled[4], "a4" } } };
			const std::array<MenuUI::ToggleChoice, 5> second{ { { "Faces", &enabled[5], "b0" }, { "Skin", &enabled[6], "b1" }, { "Hair", &enabled[7], "b2" }, { "Armour", &enabled[8], "b3" }, { "Weapons", &enabled[9], "b4" } } };
			auto grids = [&] {
				const Util::Widgets::ControlLayout layout;
				MenuUI::ToggleGrid("Types", first, 220);
				MenuUI::ToggleGrid("Materials", second, 220);
			};
			frame(grids);
			frame(grids);
			for (int i = 0; i < 5; ++i)
				require(std::abs(Util::controls.at(std::format("a{}", i)).Min.x - Util::controls.at(std::format("b{}", i)).Min.x) < 1, "checkbox groups share aligned responsive columns");
			require(Util::controls.at("a4").Min.y > Util::controls.at("a0").Min.y, "wide checkbox targets wrap onto another row");
			click(Util::controls.at("b1").GetCenter(), grids);
			require(enabled[6] && std::count(enabled.begin(), enabled.end(), true) == 1, "aligned checkbox grid edits only the clicked setting");
		}

		for (const bool headset : { false, true }) {
			globals::features::vr.headset = headset;
			struct GrassCase
			{
				const char* section;
				const char* label;
				float GrassPolicy::Settings::* member;
			};
			const GrassCase cases[]{
				{ "density", "Full-density grass size", &GrassPolicy::Settings::FullDetailPixelSize },
				{ "meshes", "Middle LOD size", &GrassPolicy::Settings::MidLODPixelSize },
				{ "meshes", "Far LOD size", &GrassPolicy::Settings::FarLODPixelSize },
				{ "meshes", "LOD transition width", &GrassPolicy::Settings::MeshLODBandPixels },
				{ "meshes", "Smallest far billboard size", &GrassPolicy::Settings::FarLODMinPixelSize },
				{ "meshes", "Far minimum density", &GrassPolicy::Settings::FarLODMinDensity },
				{ "meshes", "Far maximum density", &GrassPolicy::Settings::FarLODMaxDensity },
				{ "meshes", "Billboard coverage bias", &GrassPolicy::Settings::FarLODCoverageBias },
				{ "distance", "Grass render distance", &GrassPolicy::Settings::RenderDistanceOverride }
			};
			for (const auto& test : cases) {
				GrassOptimizations grass;
				grass.settings.EnableMeshLOD = true;
				grass.settings.FarLODOptimization = true;
				grass.settings.FarLODMinDensity = .013f;
				// Saved thresholds need not lie on the displayed decimal grid.
				grass.settings.MinPixelSize = 2.013f;
				grass.settings.MidLODPixelSize = 8.017f;
				auto draw = [&] { grass.DrawControls(true, test.section); };
				frame(draw);
				frame(draw);
				for (const bool upper : { false, true }) {
					const auto control = grassSliders.at(test.label);
					const float expected = upper ? control.maximum : control.minimum;
					const auto target = upper ? control.finish : control.start;
					io.AddMousePosEvent(target.x, target.y);
					frame(draw);
					io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
					frame(draw);
					// Drag past the end even if the numeric readout changes the track width.
					io.AddMousePosEvent(target.x + (upper ? 100 : -100), target.y);
					frame(draw);
					io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
					frame(draw);
					const auto actual = grass.GetSettings();
					if (!actual.Valid() || std::abs(actual.*test.member - expected) > .0001f)
						throw std::runtime_error(std::format("Grass slider '{}' did not retain its {} endpoint (headset={}): expected {}, got {}",
							test.label, upper ? "upper" : "lower", headset, expected, actual.*test.member));
					if (test.member == &GrassPolicy::Settings::MidLODPixelSize && !upper)
						require(actual.FarLODPixelSize == actual.MidLODPixelSize, "lowering middle LOD keeps the far threshold valid at the same minimum");
				}

				const auto typeNumber = [&](const char* text) {
					io.AddKeyEvent(ImGuiMod_Ctrl, true);
					key(ImGuiKey_A, draw);
					io.AddKeyEvent(ImGuiMod_Ctrl, false);
					io.AddInputCharactersUTF8(text);
					frame(draw);
					key(ImGuiKey_Enter, draw);
				};
				const bool distance = test.member == &GrassPolicy::Settings::RenderDistanceOverride;
				const float entered = distance ? 100.0f : test.member == &GrassPolicy::Settings::FullDetailPixelSize ? 2.029f :
				                                                                                                       .019f;
				const auto text = std::format("{}", entered);
				const auto beforeEntry = grass.GetSettings().*test.member;
				click(grassSliders.at(test.label).number, draw);
				if (headset) {
					frame(draw);
					require(!GImGui->OpenPopupStack.empty(), "grass number pad opens");
					click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), draw);
					for (const char digit : text) {
						if (digit == '.') {
							click(Util::controls.at("Add a decimal point.").GetCenter(), draw);
						} else {
							const auto zero = Util::controls.at("Add this digit.");
							const int value = digit - '0';
							const int column = value ? (value - 1) % 3 - 1 : 0;
							const int row = value ? -1 - (value - 1) / 3 : 0;
							click({ zero.GetCenter().x + column * (zero.GetWidth() + ImGui::GetStyle().ItemSpacing.x),
									  zero.GetCenter().y + row * (zero.GetHeight() + ImGui::GetStyle().ItemSpacing.y) },
								draw);
						}
					}
					require(grass.GetSettings().*test.member == beforeEntry, "grass number pad stages edits until Apply");
					click(Util::controls.at("Use this value.").GetCenter(), draw);
					require(GImGui->OpenPopupStack.empty(), "valid grass number pad entry closes");
				} else {
					click(grassSliders.at(test.label).number, draw);
					frame(draw);
					typeNumber(text.c_str());
				}
				require(grass.GetSettings().Valid() && grass.GetSettings().*test.member == entered, "grass numeric entry preserves valid precision beyond the display format");

				if (!headset && !distance) {
					for (const bool upper : { false, true }) {
						const auto control = grassSliders.at(test.label);
						io.AddKeyEvent(ImGuiMod_Ctrl, true);
						click(control.start, draw);
						io.AddKeyEvent(ImGuiMod_Ctrl, false);
						frame(draw);
						require(GImGui->TempInputId != 0, "grass Ctrl-click opens native numeric input");
						typeNumber(upper ? "1000000" : "-1");
						const auto actual = grass.GetSettings();
						if (!actual.Valid() || actual.*test.member != (upper ? control.maximum : control.minimum))
							throw std::runtime_error(std::format("Grass slider '{}' numeric input did not clamp to {}: got {}",
								test.label, upper ? control.maximum : control.minimum, actual.*test.member));
					}
				}
			}
		}

		{
			float scale = .2f;
			int completed = 0;
			ImRect number;
			globals::features::vr.headset = true;
			auto drag = [&] {
				ImGui::SetNextItemWidth(300);
				Util::Widgets::SliderFloat("Smooth scale", &scale, 0, 1, "%.2f");
				completed += ImGui::IsItemDeactivatedAfterEdit() ? 1 : 0;
				number = Util::controls.at(globals::features::vr.headset ? "Click to open the number pad." : "Double-click to enter a value.");
			};
			frame(drag);
			frame(drag);
			const ImVec2 end{ number.Min.x - ImGui::GetStyle().ItemInnerSpacing.x - 2, number.GetCenter().y };
			io.AddMousePosEvent(end.x, end.y);
			frame(drag);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
			frame(drag);
			require(scale > .2f && scale < .9f, "headset slider press is damped instead of jumping to its target");
			for (int i = 0; i < 30; ++i)
				frame(drag);
			require(scale >= .99f, "headset slider reaches the target without rounding dead zones");
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(drag);
			require(scale == 1 && completed == 1, "release commits the exact slider endpoint once");
			frame(drag);
			require(scale == 1 && completed == 1, "a released slider does not keep changing settings");
			globals::features::vr.headset = false;
			scale = .2f;
			click(end, drag);
			require(scale == 1 && completed == 2, "desktop sliders retain immediate native input");
		}

		{
			float scale = .2f;
			bool disabled = false, cancelCapture = false;
			ImRect number;
			globals::features::vr.headset = true;
			auto draw = [&] {
				if (cancelCapture)
					ImGui::ClearActiveID();
				Util::DisableGuard guard(disabled);
				ImGui::SetNextItemWidth(300);
				Util::Widgets::SliderFloat("Interrupted scale", &scale, 0, 1, "%.2f");
				number = Util::controls.at("Click to open the number pad.");
			};
			frame(draw);
			frame(draw);
			const ImVec2 end{ number.Min.x - ImGui::GetStyle().ItemInnerSpacing.x - 2, number.GetCenter().y };
			const auto beginDrag = [&] {
				scale = .2f;
				io.AddMousePosEvent(end.x, end.y);
				frame(draw);
				io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
				frame(draw);
				require(scale > .2f && scale < .9f, "a new drag starts from its current value");
			};
			beginDrag();
			const float trackingLost = scale;
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			frame(draw);
			require(scale == trackingLost, "an invalid pointer sample must not move an active slider");
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(draw);
			require(scale == trackingLost, "tracking loss cancels slider damping without snapping to a stale target");
			beginDrag();
			const float captureLost = scale;
			cancelCapture = true;
			frame(draw);
			require(scale == captureLost, "lost mouse capture must not finalize an unfinished drag");
			cancelCapture = false;
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(draw);
			beginDrag();
			const float unavailable = scale;
			disabled = true;
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(draw);
			require(scale == unavailable, "a disabled slider cannot finalize a pending smoothed edit");
			disabled = false;
			for (int i = 0; i < 5; ++i)
				frame(draw);
			require(scale == unavailable, "an interrupted slider does not retain delayed setting writes");
		}

		{
			int count = 0;
			double logarithmic = .01;
			ImRect countNumber, logNumber;
			globals::features::vr.headset = true;
			auto draw = [&] {
				ImGui::SetNextItemWidth(300);
				Util::Widgets::SliderInt("Smooth count", &count, 0, 100, "%d", ImGuiSliderFlags_NoInput);
				countNumber = Util::controls.at("Click to open the number pad.");
				ImGui::SetNextItemWidth(300);
				const double lower = .01, upper = 100;
				Util::Widgets::SliderScalar("Smooth log", ImGuiDataType_Double, &logarithmic, &lower, &upper, "%.3f", ImGuiSliderFlags_Logarithmic);
				logNumber = Util::controls.at("Click to open the number pad.");
			};
			frame(draw);
			frame(draw);
			const auto dragToEnd = [&](const ImRect& number) {
				io.AddMousePosEvent(number.Min.x - ImGui::GetStyle().ItemInnerSpacing.x - 2, number.GetCenter().y);
				frame(draw);
				io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
				frame(draw);
			};
			dragToEnd(countNumber);
			require(count > 0 && count < 100, "integer tracks remain smoothed when direct entry is disabled");
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(draw);
			require(count == 100, "integer slider release preserves its exact range endpoint");
			dragToEnd(logNumber);
			require(logarithmic > .01 && logarithmic < 10, "logarithmic sliders are smoothed in track space");
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			frame(draw);
			require(logarithmic == 100, "logarithmic release preserves its exact range endpoint");
		}

		float value = .5f;
		bool disabled = false;
		ImGuiSliderFlags sliderFlags = 0;
		int completedEdits = 0;
		int sliderClicks = 0;
		auto drawSlider = [&] {
			Util::DisableGuard guard(disabled);
			ImGui::SetNextItemWidth(300);
			Util::Widgets::SliderFloat("Strength", &value, 0, 1, "%.2f", sliderFlags);
			completedEdits += ImGui::IsItemDeactivatedAfterEdit() ? 1 : 0;
			sliderClicks += ImGui::IsItemClicked() ? 1 : 0;
		};
		globals::features::vr.headset = true;
		frame(drawSlider);
		frame(drawSlider);
		auto bounds = Util::controls.at("Adjust Strength. Click the value to open the number pad.");
		ImVec2 number(bounds.Min.x + 290, bounds.Min.y + ImGui::GetFrameHeight() * .5f);
		click(number, drawSlider);
		frame(drawSlider);
		require(!GImGui->OpenPopupStack.empty(), "one headset click opens keypad");
		require(value == .5f, "opening keypad preserves value");
		click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), drawSlider);
		click(Util::controls.at("Add this digit.").GetCenter(), drawSlider);
		// The last digit help belongs to 0, producing a valid zero.
		require(value == .5f, "draft editing preserves value");
		frame(drawSlider);
		frame(drawSlider);
		click(Util::controls.at("Keep the previous value.").GetCenter(), drawSlider);
		frame(drawSlider);

		require(value == .5f && GImGui->OpenPopupStack.empty(), "cancel discards draft");
		for (int i = 0; i < 25; ++i) frame(drawSlider);
		click(number, drawSlider);
		frame(drawSlider);
		click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), drawSlider);
		click(Util::controls.at("Add this digit.").GetCenter(), drawSlider);
		disabled = true;
		frame(drawSlider);
		click(Util::controls.at("Use this value.").GetCenter(), drawSlider);
		require(value == .5f, "disabled control cannot commit an open draft");
		disabled = false;
		frame(drawSlider);
		click(Util::controls.at("Use this value.").GetCenter(), drawSlider);
		require(value == 0 && GImGui->OpenPopupStack.empty(), "apply commits a valid draft once");
		require(completedEdits == 1, "keypad Apply publishes exactly one completed slider edit");
		globals::features::vr.headset = false;
		for (int i = 0; i < 25; ++i) frame(drawSlider);
		click(number, drawSlider);
		click(number, drawSlider);
		frame(drawSlider);
		require(GImGui->OpenPopupStack.empty(), "desktop double-click uses keyboard entry");
		key(ImGuiKey_Escape, drawSlider);
		require(value == 0, "desktop cancel preserves value");
		for (int i = 0; i < 25; ++i) frame(drawSlider);
		click(number, drawSlider);
		click(number, drawSlider);
		frame(drawSlider);
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		key(ImGuiKey_A, drawSlider);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		io.AddInputCharactersUTF8("0.75");
		frame(drawSlider);
		key(ImGuiKey_Enter, drawSlider);
		require(value == .75f, "desktop keyboard entry applies on Enter");
		require(completedEdits == 2, "desktop Enter publishes exactly one completed slider edit");
		ImRect focusButton;
		auto drawTabbedSlider = [&] {
			ImGui::Button("Before slider");
			focusButton = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
			drawSlider();
		};
		frame(drawTabbedSlider);
		frame(drawTabbedSlider);
		click(focusButton.GetCenter(), drawTabbedSlider);
		// The first Tab enables keyboard navigation after mouse interaction.
		key(ImGuiKey_Tab, drawTabbedSlider);
		key(ImGuiKey_Tab, drawTabbedSlider);
		frame(drawTabbedSlider);
		frame(drawTabbedSlider);
		require(GImGui->TempInputId != 0, "Tab retains native slider number editing");
		io.AddInputCharactersUTF8("1.5");
		frame(drawTabbedSlider);
		key(ImGuiKey_Enter, drawTabbedSlider);
		require(value == 1.5f, "native keyboard editing retains caller clamping policy");
		require(completedEdits == 3, "native keyboard editing publishes completion");
		value = .5f;
		frame(drawSlider);
		const ImVec2 track(bounds.Min.x + 60, number.y);
		click(track, drawSlider);
		require(value != .5f && completedEdits == 4, "mouse drag retains native value and completion events");
		value = 0;
		globals::features::vr.headset = true;
		sliderFlags = static_cast<ImGuiSliderFlags>(ImGuiSliderFlags_ReadOnly) | ImGuiSliderFlags_NoInput;
		for (int i = 0; i < 25; ++i) frame(drawSlider);
		click(number, drawSlider);
		click(number, drawSlider);
		frame(drawSlider);
		require(GImGui->OpenPopupStack.empty() && value == 0, "weather-locked numeric controls stay read-only");
		const int previousClicks = sliderClicks;
		click(track, drawSlider);
		require(sliderClicks == previousClicks + 1 && value == 0, "read-only weather controls still report clicks to their editor handler");
		sliderFlags = 0;
		value = std::numeric_limits<float>::quiet_NaN();
		frame(drawSlider);
		require(std::isnan(value), "unavailable settings are not silently overwritten");
		value = .5f;
		frame([&] {
			int choice = 1;
			Util::Widgets::SliderInt("Profile", &choice, 0, 3, "Balanced");
			double logarithmic = 2;
			const double minimum = .01, maximum = 10;
			Util::Widgets::SliderScalar("Log", ImGuiDataType_Double, &logarithmic, &minimum, &maximum, "%.2f", ImGuiSliderFlags_Logarithmic);
		});
		frame([&] { float vector[3]{1,2,3}; Util::Widgets::SliderFloat3("Position", vector, 0, 5); });

		float deferredPitch = -25;
		int pitchCommits = 0;
		bool showPitch = true;
		bool pitchDisabled = false;
		auto drawPitch = [&] {
			if (showPitch) {
				ImGui::BeginDisabled(pitchDisabled);
				ImGui::SetNextItemWidth(300);
				pitchCommits += Util::Widgets::SliderFloatOnRelease("Wand test pitch", &deferredPitch, -90, 90, "%+.1f deg", ImGuiSliderFlags_AlwaysClamp) ? 1 : 0;
				ImGui::EndDisabled();
			}
		};
		globals::features::vr.headset = true;
		frame(drawPitch);
		frame(drawPitch);
		const auto pitchBounds = Util::controls.at("Adjust Wand test pitch. Click the value to open the number pad.");
		const ImVec2 pitchTrack(pitchBounds.Min.x + 140, pitchBounds.Min.y + ImGui::GetFrameHeight() * .5f);
		const ImVec2 pitchNumber(pitchBounds.Min.x + 290, pitchTrack.y);
		io.AddMousePosEvent(pitchTrack.x, pitchTrack.y);
		frame(drawPitch);
		io.AddMouseButtonEvent(0, true);
		for (int i = 0; i < 8; ++i) frame(drawPitch);
		require(deferredPitch == -25 && pitchCommits == 0, "wand pitch remains unchanged throughout a drag");
		io.AddMouseButtonEvent(0, false);
		frame(drawPitch);
		require(deferredPitch != -25 && pitchCommits == 1, "wand pitch applies once on release");
		const float releasedPitch = deferredPitch;
		for (int i = 0; i < 25; ++i) frame(drawPitch);
		io.AddMousePosEvent(pitchTrack.x - 60, pitchTrack.y);
		frame(drawPitch);
		io.AddMouseButtonEvent(0, true);
		for (int i = 0; i < 4; ++i) frame(drawPitch);
		io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		io.AddMouseButtonEvent(0, false);
		frame(drawPitch);
		require(deferredPitch == releasedPitch && pitchCommits == 1, "lost tracking cancels the staged pitch change");
		io.AddMousePosEvent(pitchTrack.x - 60, pitchTrack.y);
		frame(drawPitch);
		io.AddMouseButtonEvent(0, true);
		frame(drawPitch);
		showPitch = false;
		frame(drawPitch);
		io.AddMouseButtonEvent(0, false);
		frame(drawPitch);
		showPitch = true;
		frame(drawPitch);
		require(deferredPitch == releasedPitch && pitchCommits == 1, "closing the pitch control discards its draft");
		for (int i = 0; i < 25; ++i) frame(drawPitch);
		click(pitchNumber, drawPitch);
		frame(drawPitch);
		require(!GImGui->OpenPopupStack.empty(), "deferred pitch retains single-click headset number entry");
		click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), drawPitch);
		click(Util::controls.at("Add this digit.").GetCenter(), drawPitch);
		require(deferredPitch == releasedPitch, "numeric pitch is staged until Apply");
		click(Util::controls.at("Use this value.").GetCenter(), drawPitch);
		require(deferredPitch == 0 && pitchCommits == 2, "numeric pitch Apply commits exactly once");
		globals::features::vr.headset = false;
		for (int i = 0; i < 25; ++i) frame(drawPitch);
		click(pitchNumber, drawPitch);
		click(pitchNumber, drawPitch);
		frame(drawPitch);
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		key(ImGuiKey_A, drawPitch);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		io.AddInputCharactersUTF8("-40");
		frame(drawPitch);
		require(deferredPitch == 0, "desktop numeric pitch remains staged until Enter");
		key(ImGuiKey_Enter, drawPitch);
		require(deferredPitch == -40 && pitchCommits == 3, "desktop Enter commits a deferred pitch edit");
		globals::features::vr.headset = true;
		for (int i = 0; i < 25; ++i) frame(drawPitch);
		io.AddMousePosEvent(pitchTrack.x, pitchTrack.y);
		frame(drawPitch);
		io.AddMouseButtonEvent(0, true);
		for (int i = 0; i < 4; ++i) frame(drawPitch);
		pitchDisabled = true;
		io.AddMouseButtonEvent(0, false);
		frame(drawPitch);
		require(deferredPitch == -40 && pitchCommits == 3, "a control disabled on release discards its staged pitch");
		pitchDisabled = false;
		frame(drawPitch);
		globals::features::vr.headset = false;
		for (int i = 0; i < 25; ++i) frame(drawPitch);
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		click(pitchTrack, drawPitch);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		frame(drawPitch);
		require(GImGui->TempInputId != 0, "deferred pitch retains native keyboard editing");
		io.AddInputCharactersUTF8("130");
		frame(drawPitch);
		require(deferredPitch == -40, "native numeric edit does not change the ray while typing");
		key(ImGuiKey_Enter, drawPitch);
		require(deferredPitch == 90 && pitchCommits == 4, "native pitch entry applies on Enter within safe angle bounds");

		struct NeuralSliderCase
		{
			const char* label;
			uint32_t Upscaling::Settings::* member;
			void (*draw)(Upscaling::Settings&);
			uint32_t minimum, maximum;
		};
		for (const auto& test : {
				 NeuralSliderCase{ "NR Model Resolution", &Upscaling::Settings::neuralRenderingModelResolutionPercent, DrawNeuralModelResolutionSettings, 30, 100 },
				 NeuralSliderCase{ "Face detail protection", &Upscaling::Settings::neuralRenderingFaceDetailProtectionPercent, DrawNeuralModelResolutionSettings, 0, 100 },
				 NeuralSliderCase{ "NR confidence rejection", &Upscaling::Settings::neuralRenderingConfidenceRejectionPercent, DrawNeuralModelResolutionSettings, 0, 100 },
				 NeuralSliderCase{ "NR central area", &Upscaling::Settings::neuralRenderingCentralAreaPercent, DrawNeuralCentralAreaSettings, 25, 100 },
				 NeuralSliderCase{ "NR central feather", &Upscaling::Settings::neuralRenderingCentralFeatherPixels, DrawNeuralCentralAreaSettings, 0, 256 } }) {
			const bool previousDeveloperMode = globals::stateStorage.developerMode;
			globals::stateStorage.developerMode = true;
			const SKSE::stl::scope_exit restoreDeveloperMode([previousDeveloperMode] { globals::stateStorage.developerMode = previousDeveloperMode; });
			Upscaling::Settings neuralSettings;
			neuralSettings.neuralRenderingPeripheralCompressionPercent = 100;
			neuralSettings.neuralRenderingCentralAreaPercent = 75;
			const auto initialValue = neuralSettings.*test.member;
			auto drawNeuralSlider = [&] {
				ImGui::PushItemWidth(300);
				const SKSE::stl::scope_exit restoreWidth([] { ImGui::PopItemWidth(); });
				test.draw(neuralSettings);
			};
			globals::features::vr.headset = false;
			frame(drawNeuralSlider);
			frame(drawNeuralSlider);
			auto sliderBounds = Util::controls.at(std::format("Adjust {}. Double-click the value to enter a number.", test.label));
			const ImVec2 sliderNumber(sliderBounds.Min.x + 290, sliderBounds.Min.y + ImGui::GetFrameHeight() * .5f);
			io.AddMousePosEvent(sliderBounds.Min.x + 70, sliderNumber.y);
			frame(drawNeuralSlider);
			io.AddMouseButtonEvent(0, true);
			frame(drawNeuralSlider);
			io.AddMousePosEvent(sliderBounds.Min.x + 140, sliderNumber.y);
			frame(drawNeuralSlider);
			require(neuralSettings.*test.member == initialValue, "NR slider must not resize while dragging");
			io.AddMouseButtonEvent(0, false);
			frame(drawNeuralSlider);
			const auto draggedValue = neuralSettings.*test.member;
			require(draggedValue > test.minimum && draggedValue < test.maximum, "NR slider applies after releasing the slider");

			globals::features::vr.headset = true;
			for (int i = 0; i < 25; ++i) frame(drawNeuralSlider);
			click(sliderNumber, drawNeuralSlider);
			frame(drawNeuralSlider);
			require(!GImGui->OpenPopupStack.empty(), std::format("{} supports the headset keypad", test.label).c_str());
			click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), drawNeuralSlider);
			auto zeroKey = Util::controls.at("Add this digit.");
			const auto backspace = Util::controls.at("Remove the last digit.");
			const auto clear = Util::controls.at("Clear this entry. Your setting is unchanged.");
			const ImVec2 keyGap{ clear.Min.x - backspace.Max.x, clear.Min.y - zeroKey.Max.y };
			// The keypad's 7 is three rows above and one column left of 0.
			const ImVec2 sevenKey(zeroKey.GetCenter().x - zeroKey.GetWidth() - keyGap.x,
				zeroKey.GetCenter().y - 3 * (zeroKey.GetHeight() + keyGap.y));
			click(sevenKey, drawNeuralSlider);
			click(Util::controls.at("Add this digit.").GetCenter(), drawNeuralSlider);
			require(neuralSettings.*test.member == draggedValue, "NR slider keypad stages a draft without resizing");
			frame(drawNeuralSlider);
			frame(drawNeuralSlider);
			click(Util::controls.at("Use this value.").GetCenter(), drawNeuralSlider);
			require(neuralSettings.*test.member == 70 && GImGui->OpenPopupStack.empty(), "NR slider keypad Apply commits the deferred integer setting");
			for (int i = 0; i < 25; ++i) frame(drawNeuralSlider);
			click(sliderNumber, drawNeuralSlider);
			frame(drawNeuralSlider);
			click(Util::controls.at("Clear this entry. Your setting is unchanged.").GetCenter(), drawNeuralSlider);
			frame(drawNeuralSlider);
			frame(drawNeuralSlider);
			click(Util::controls.at("Keep the previous value.").GetCenter(), drawNeuralSlider);
			require(neuralSettings.*test.member == 70 && GImGui->OpenPopupStack.empty(), "NR slider keypad Cancel preserves the setting");

			globals::features::vr.headset = false;
			for (int i = 0; i < 25; ++i) frame(drawNeuralSlider);
			click(sliderNumber, drawNeuralSlider);
			click(sliderNumber, drawNeuralSlider);
			frame(drawNeuralSlider);
			io.AddKeyEvent(ImGuiMod_Ctrl, true);
			key(ImGuiKey_A, drawNeuralSlider);
			io.AddKeyEvent(ImGuiMod_Ctrl, false);
			io.AddInputCharactersUTF8("85");
			frame(drawNeuralSlider);
			require(neuralSettings.*test.member == 70, "NR slider desktop entry stages a draft");
			key(ImGuiKey_Enter, drawNeuralSlider);
			require(neuralSettings.*test.member == 85, "NR slider desktop Enter commits the deferred integer setting");
		}

		globals::features::vr.headset = true;
		value = .5f;
		disabled = false;
		for (int i = 0; i < 25; ++i) frame(drawSlider);
		click(number, drawSlider);
		click(number, drawSlider);
		frame(drawSlider);
		require(!GImGui->OpenPopupStack.empty(), "keypad opens before the setting becomes unavailable");
		disabled = true;
		frame(drawSlider);
		click(Util::controls.at("Keep the previous value.").GetCenter(), drawSlider);
		require(GImGui->OpenPopupStack.empty() && value == .5f, "an unavailable setting must still allow keypad cancellation");
		disabled = false;
		{
			using namespace LightLimitFixDetail::ShadowCulling;
			const auto revealShadowControl = [&](const char* label, const std::function<void()>& draw) {
				frame(draw);
				frame([&] {
					draw();
					ImGui::SetScrollFromPosY(shadowControls.at(label).center.y - ImGui::GetWindowPos().y, .5f);
				});
				frame(draw);
			};
			const auto clickShadowControl = [&](const char* label, const std::function<void()>& draw) {
				revealShadowControl(label, draw);
				click(shadowControls.at(label).center, draw);
			};
			for (const bool advanced : { false, true }) {
				for (const bool point : { false, true }) {
					for (const bool particle : { false, true }) {
						LLFShadowsFixture shadows;
						shadows.contact = point;
						shadows.settings.EnableParticleContactShadows = particle;
						const auto draw = [&] { shadows.DrawContactShadowSettings(advanced); };
						shadowControls.clear();
						frame(draw);
						frame(draw);
						require(!shadowControls.at("Enable Point Light Contact Shadows").disabled && !shadowControls.at("Enable Particle Contact Shadows").disabled,
							"Point and particle contact-shadow switches remain independently editable");
						require(shadowControls.at("Interiors Only").disabled == (!point && !particle), "Either contact-shadow type enables shared coverage");
						if (advanced) {
							require(shadowControls.at("Strict Light Budget").disabled == !point && shadowControls.at("Particle Budget per Cluster").disabled == !particle,
								"Each contact-shadow switch gates only its own light budget");
							require(shadowControls.at("Cached Lights per Cluster").disabled == (!point && !particle), "Either contact-shadow type enables the shared cached budget");
						} else {
							require(!shadowControls.contains("Strict Light Budget") && !shadowControls.contains("Particle Budget per Cluster") && !shadowControls.contains("Cached Lights per Cluster"),
								"Basic performance controls omit advanced budget sliders");
						}
						clickShadowControl("Enable Particle Contact Shadows", draw);
						require(shadows.settings.EnableParticleContactShadows != particle && shadows.contact == point, "Particle contact shadows can be switched without changing point shadows");
						clickShadowControl("Enable Point Light Contact Shadows", draw);
						require(shadows.contact != point && shadows.settings.EnableParticleContactShadows != particle, "Point contact shadows can be switched without changing particle shadows");
					}
				}
			}
			for (const bool sps : { false, true }) {
				conflict = sps;
				available = !sps;
				for (const bool contact : { false, true }) {
					LLFShadowsFixture shadows;
					shadows.contact = contact;
					const auto draw = [&] { shadows.Draw(); };
					frame(draw);
					frame(draw);
					const auto original = shadows.settings.ShadowCulling;
					const char* previousControl = "Include movable world-object shadows";
					for (const char* control : { "Cull small sun shadows", "Sun shadow distance", "Sun shadow radius limit", "Sun shadow angular limit",
							 "Cull small point-light shadows", "Point shadow distance", "Point shadow radius limit", "Point shadow angular limit",
							 "Skip a light's own flame holder", "Carried light near-shadow cutoff", "Cull distant character shadows", "Character shadow distance",
							 "Cull small character-part shadows", "Small part radius", "Small part cutoff distance", "Small part return distance" }) {
						require(shadowControls.at(previousControl).center.y < shadowControls.at(control).center.y, "Related shadow controls remain in contiguous groups");
						previousControl = control;
					}
					for (const char* slider : { "Sun shadow distance", "Point shadow distance", "Character shadow distance" }) {
						const auto observed = shadowControls.at(slider);
						require(observed.minimum == 5 && observed.maximum == 300, "Existing shadow distance sliders retain 5..300 metres");
					}
					for (const char* slider : { "Small part cutoff distance", "Small part return distance" }) {
						const auto observed = shadowControls.at(slider);
						const float maximum = std::string_view(slider) == "Small part cutoff distance" ? MaximumDistanceMeters : original.actorPartDistanceMeters;
						require(observed.minimum == 0 && observed.maximum == maximum, "Actor-part sliders expose ordered metre ranges");
					}
					const auto radius = shadowControls.at("Small part radius");
					require(radius.minimum == 0 && radius.maximum == MaximumActorPartRadiusCentimeters, "Actor-part radius uses bounded centimetres with zero/off");
					for (const char* control : { "Cull small sun shadows", "Cull small point-light shadows", "Skip a light's own flame holder", "Carried light near-shadow cutoff", "Include movable world-object shadows", "Near-light shadow fast path", "Sun shadow radius limit", "Point shadow radius limit", "Sun shadow angular limit", "Point shadow angular limit", "Cull distant character shadows", "Cull small character-part shadows", "Include indoor point-light shadows", "Sun shadow distance", "Point shadow distance", "Character shadow distance", "Small part radius", "Small part cutoff distance", "Small part return distance" }) {
						const auto observed = shadowControls.at(control);
						require(observed.disabled == sps, "SPS alone gates native shadow controls independently of contact shadows");
						require(!sps || observed.alpha < shadowControls.at("Enable Point Light Contact Shadows").alpha, "SPS greys native shadow controls while leaving contact shadows bright");
						if (sps)
							clickShadowControl(control, draw);
					}
					require(shadows.settings.ShadowCulling == original, "disabled shadow controls reject clicks and preserve preferences");
					clickShadowControl("Enable Point Light Contact Shadows", draw);
					require(shadows.contact != contact, "contact shadows stay editable when SPS is installed");
					if (!sps) {
						clickShadowControl("Include movable world-object shadows", draw);
						require(shadows.settings.ShadowCulling.worldObjects != original.worldObjects, "world shadow coverage can be toggled independently");
						clickShadowControl("Near-light shadow fast path", draw);
						require(shadows.settings.ShadowCulling.pointLightFastPath != original.pointLightFastPath, "point-light fast path can be toggled independently");
						clickShadowControl("Carried light near-shadow cutoff", draw);
						require(shadows.settings.ShadowCulling.carriedLightNearCutoff != original.carriedLightNearCutoff, "carried cutoff can be toggled independently");
						clickShadowControl("Skip a light's own flame holder", draw);
						require(shadows.settings.ShadowCulling.skipFlameEnclosure != original.skipFlameEnclosure, "flame-holder shadows can be toggled independently");
						clickShadowControl("Cull small sun shadows", draw);
						require(shadows.settings.ShadowCulling.sun != original.sun, "native shadow controls remain editable without SPS");
						require(shadowControls.at("Sun shadow distance").disabled && shadowControls.at("Sun shadow radius limit").disabled && shadowControls.at("Sun shadow angular limit").disabled,
							"Sun culling toggle greys only its dependent sliders");
						require(!shadowControls.at("Point shadow distance").disabled && !shadowControls.at("Small part radius").disabled, "Other shadow groups remain editable with sun culling off");
						clickShadowControl("Cull small point-light shadows", draw);
						require(shadowControls.at("Point shadow distance").disabled && !shadowControls.at("Include indoor point-light shadows").disabled && !shadowControls.at("Near-light shadow fast path").disabled,
							"Shared indoor coverage and fast path remain independent of world-object point-light culling");
						clickShadowControl("Cull distant character shadows", draw);
						require(shadowControls.at("Character shadow distance").disabled && !shadowControls.at("Small part radius").disabled, "Small parts remain independent of distant-character culling");
						clickShadowControl("Cull small character-part shadows", draw);
						require(shadows.settings.ShadowCulling.smallActorParts != original.smallActorParts, "actor-part culling can be toggled independently");
						require(shadowControls.at("Small part radius").disabled && shadowControls.at("Small part cutoff distance").disabled && shadowControls.at("Small part return distance").disabled,
							"Small-part toggle greys all of its sliders without losing their values");
						require(shadows.settings.ShadowCulling.actorPartRadiusCentimeters == original.actorPartRadiusCentimeters &&
									shadows.settings.ShadowCulling.actorPartDistanceMeters == original.actorPartDistanceMeters &&
									shadows.settings.ShadowCulling.actorPartReturnDistanceMeters == original.actorPartReturnDistanceMeters,
							"Disabling small-part culling preserves slider preferences");
					}
				}
			}
			conflict = false;
			available = true;
			LLFShadowsFixture noticeShadows;
			const auto drawShadowNotice = [&] {
				MenuUI::PageNoticeScope notices;
				notices.Reserve();
				noticeShadows.Draw();
			};
			frame(drawShadowNotice);
			const auto shadowPosition = shadowControls.at("Cull small sun shadows").center;
			available = false;
			failure = "Shadow resources unavailable. A long failure explanation must stay in the header tooltip rather than moving controls.";
			frame(drawShadowNotice);
			require(shadowControls.at("Cull small sun shadows").center.y == shadowPosition.y,
				"Native shadow failure feedback must not move the controls");
			require(shadowControls.at("Cull small sun shadows").disabled && !shadowControls.at("Enable Point Light Contact Shadows").disabled,
				"Native shadow failure leaves independent contact shadows editable");
			failure.clear();
			available = true;
			globals::features::vr.headset = false;
			Settings tuned;
			const auto draw = [&] {
				ImGui::PushItemWidth(300);
				const SKSE::stl::scope_exit restoreWidth([] { ImGui::PopItemWidth(); });
				DrawSettings(tuned, true);
			};
			const auto enter = [&](const char* label, const char* text) {
				revealShadowControl(label, draw);
				const auto bounds = Util::controls.at(std::format("Adjust {}. Double-click the value to enter a number.", label));
				io.AddKeyEvent(ImGuiMod_Ctrl, true);
				click({ bounds.Min.x + 30, bounds.Min.y + ImGui::GetFrameHeight() * .5f }, draw);
				io.AddKeyEvent(ImGuiMod_Ctrl, false);
				frame(draw);
				require(GImGui->TempInputId != 0, "Actor-part slider supports native numeric entry");
				io.AddInputCharactersUTF8(text);
				frame(draw);
				key(ImGuiKey_Enter, draw);
				Validate(tuned);
			};
			enter("Point shadow radius limit", "205");
			require(tuned.torchRadiusLimit == 205 && tuned.sunRadiusLimit == 150, "Point radius is independently editable");
			enter("Sun shadow radius limit", "5000");
			require(tuned.sunRadiusLimit == MaximumShadowRadius, "Sun radius numeric entry is bounded");
			enter("Point shadow angular limit", "0.01");
			require(tuned.torchAngularSize == 0.01 && tuned.sunAngularSize == 0.035, "Point angular threshold is independently editable");
			enter("Sun shadow angular limit", "0");
			require(tuned.sunAngularSize == MinimumAngularSize, "Sun angular numeric entry is bounded");
			enter("Small part radius", "25");
			require(tuned.actorPartRadiusCentimeters == 25, "Small part size is independently editable in centimetres");
			enter("Small part radius", "100");
			require(tuned.actorPartRadiusCentimeters == MaximumActorPartRadiusCentimeters, "Small part size numeric entry is bounded");
			enter("Small part radius", "0");
			require(!tuned.ActorPartsEnabled() && tuned.actorPartRadiusCentimeters == 0, "Zero small part size disables the policy");
			enter("Small part cutoff distance", "5");
			require(tuned.actorPartDistanceMeters == 5 && tuned.actorPartReturnDistanceMeters == 5, "Lowering cutoff clamps the return distance");
			enter("Small part return distance", "2");
			require(tuned.actorPartReturnDistanceMeters == 2, "Return distance remains independently editable");
			enter("Small part return distance", "100");
			require(tuned.actorPartReturnDistanceMeters == 5, "Return input cannot exceed the cutoff");
			enter("Small part cutoff distance", "0");
			require(tuned.actorPartDistanceMeters == 0 && tuned.actorPartReturnDistanceMeters == 5, "Zero cutoff disables without losing the return setting");
			enter("Small part return distance", "100");
			require(tuned.actorPartReturnDistanceMeters == 100, "Return can be configured while cutoff is disabled");
			enter("Small part cutoff distance", "5");
			require(tuned.actorPartReturnDistanceMeters == 5, "Re-enabling a smaller cutoff clamps the return setting");
			enter("Small part return distance", "0");
			require(!tuned.ActorPartsEnabled() && tuned.actorPartReturnDistanceMeters == 0, "Zero return slider disables the policy");
			frame(draw);
			require(tuned.smallActorParts, "Editing part distances preserves the default-on toggle");
			frame([] { ImGui::SetScrollY(0); });
			frame([] {});
		}
		bool checked = true;
		bool checkboxDisabled = false;
		ImVec2 checkboxCentre;
		auto drawCheckbox = [&] {
			const auto colorsBefore = ImGui::GetStyle();
			const auto stackBefore = GImGui->ColorStack.Size;
			ImGui::BeginDisabled(checkboxDisabled);
			Util::Widgets::Checkbox("Enabled", &checked);
			checkboxCentre = ImGui::GetItemRectMin();
			checkboxCentre.x += ImGui::GetFrameHeight() * .5f;
			checkboxCentre.y += ImGui::GetFrameHeight() * .5f;
			ImGui::EndDisabled();
			require(GImGui->ColorStack.Size == stackBefore, "checkbox styling restores its color stack");
			require(std::memcmp(colorsBefore.Colors, ImGui::GetStyle().Colors, sizeof(colorsBefore.Colors)) == 0,
				"checkbox styling must not leak into the next control");
		};
		frame(drawCheckbox);
		click(checkboxCentre, drawCheckbox);
		require(!checked, "filled checkbox can be switched off");
		click(checkboxCentre, drawCheckbox);
		require(checked, "empty checkbox can be switched on");
		checkboxDisabled = true;
		click(checkboxCentre, drawCheckbox);
		require(checked, "disabled checkbox retains its value");

		{
			bool blocked = false;
			int selection = 0;
			auto choices = [&] {
				Util::DisableGuard guard(blocked);
				MenuUI::ChoiceSetting("Quality", &selection, "Performance\0Quality\0");
			};
			frame(choices);
			frame(choices);
			click(Util::controls.at("Quality").GetCenter(), choices);
			require(selection == 1, "visible primary choices retain zero-separated option ordering");
			blocked = true;
			click(Util::controls.at("Performance").GetCenter(), choices);
			require(selection == 1, "primary choice groups respect the feature's disabled state");
			const MenuUI::Choice describedChoices[]{
				{ "fast", "Performance", "", "Uses less rendering work." },
				{ "fine", "Quality", "", "Preserves finer detail." }
			};
			const auto drawDescribedChoices = [&] {
				Util::DisableGuard guard(blocked);
				MenuUI::ChoiceSetting("Quality", &selection, describedChoices);
			};
			blocked = false;
			frame(drawDescribedChoices);
			frame(drawDescribedChoices);
			click(Util::controls.at("Uses less rendering work.").GetCenter(), drawDescribedChoices);
			require(selection == 0, "choice-specific help belongs to its selectable card");
			blocked = true;
			click(Util::controls.at("Preserves finer detail.").GetCenter(), drawDescribedChoices);
			require(selection == 0, "described choice groups retain their enclosing disabled state");

			unsigned int lightFlags = 0b1001;
			ImVec2 flagCentre;
			auto drawFlags = [&] {
				const auto itemFlags = GImGui->CurrentItemFlags;
				Util::Widgets::CheckboxFlags("Light flags", &lightFlags, 0b0011);
				flagCentre = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()).GetCenter();
				require(itemFlags == GImGui->CurrentItemFlags, "flag toggles restore mixed-value state");
			};
			frame(drawFlags);
			click(flagCentre, drawFlags);
			require(lightFlags == 0b1011, "mixed flag toggle enables its complete mask and preserves unrelated bits");
			click(flagCentre, drawFlags);
			require(lightFlags == 0b1000, "flag toggle disables only its mask");

			bool openImmediately = false;
			bool comboDisabled = false;
			bool comboPanel = false;
			bool nativeCombo = false;
			float comboThemeAlpha = .62f, comboStyleAlpha = 1;
			bool checkNativeAllocations = false;
			ImRect comboBounds;
			auto customCombo = [&] {
				auto frameColor = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
				frameColor.w = comboThemeAlpha;
				ImGui::PushStyleColor(ImGuiCol_FrameBg, frameColor);
				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, comboStyleAlpha);
				const SKSE::stl::scope_exit restoreTheme([] { ImGui::PopStyleVar(); ImGui::PopStyleColor(); });
				const auto styles = GImGui->StyleVarStack.Size;
				const auto colors = GImGui->ColorStack.Size;
				const auto fonts = GImGui->FontStack.Size;
				const auto ids = ImGui::GetCurrentWindow()->IDStack.Size;
				const auto windows = GImGui->CurrentWindowStack.Size;
				{
					const Util::Widgets::ControlLayout layout;
					Util::DisableGuard guard(comboDisabled);
					MenuUI::SectionPanelScope panels;
					if (comboPanel)
						MenuUI::SectionHeading("Dropdown surface");
					const float panelAlpha = MenuUI::SectionPanelScope::BackgroundOpacity();
					const auto tabColor = MenuUI::SettingsBarColor(ImGuiCol_FrameBg, true);
					const auto hoveredColor = MenuUI::SettingsBarColor(ImGuiCol_FrameBgHovered, true);
					const auto* draw = ImGui::GetWindowDrawList();
					const int firstVertex = draw->VtxBuffer.Size;
					if (nativeCombo) {
						const auto nativeId = ImGui::GetID("Native preset");
						const auto allocations = GImGui->DebugAllocInfo.TotalAllocCount;
						if (Util::Widgets::Native::BeginCombo("Native preset", "Natural")) {
							ImGui::Selectable("Natural");
							ImGui::EndCombo();
						}
						require(ImGui::GetItemID() == nativeId && ImGui::GetItemRectSize().y == ImGui::GetFrameHeight(),
							"native dropdown styling preserves the widget identity and frame height");
						if (checkNativeAllocations)
							require(GImGui->DebugAllocInfo.TotalAllocCount == allocations, "native dropdown styling adds no steady-state allocations");
					} else {
						if (auto combo = Util::Widgets::ComboBox("Custom preset", "Natural", 0, openImmediately)) {
							ImGui::Selectable("Natural");
							ImGui::Selectable("Strong");
						}
					}
					comboBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
					if (!openImmediately && GImGui->OpenPopupStack.empty()) {
						const bool fieldHovered = GImGui->HoveredId == ImGui::GetItemID();
						const auto normalRgb = ImGui::GetColorU32(tabColor) & ~IM_COL32_A_MASK;
						const auto hoveredRgb = ImGui::GetColorU32(hoveredColor) & ~IM_COL32_A_MASK;
						float fieldAlpha = 0;
						for (int index = firstVertex; index < draw->VtxBuffer.Size; ++index)
							if (const auto rgb = draw->VtxBuffer[index].col & ~IM_COL32_A_MASK; rgb == normalRgb || rgb == hoveredRgb)
								fieldAlpha = std::max(fieldAlpha, ImGui::ColorConvertU32ToFloat4(draw->VtxBuffer[index].col).w);
						require(std::abs(panelAlpha + fieldAlpha * (1 - panelAlpha) - tabColor.w * .75f * ImGui::GetStyle().Alpha) < .008f,
							std::format("dropdown opacity: native={}, theme={}, style={}, disabled={}, hovered={}, panel={}, field={}, target={}",
								nativeCombo, comboThemeAlpha, comboStyleAlpha, comboDisabled, fieldHovered, panelAlpha, fieldAlpha,
								tabColor.w * .75f * ImGui::GetStyle().Alpha)
								.c_str());
					}
				}
				require(styles == GImGui->StyleVarStack.Size && colors == GImGui->ColorStack.Size && fonts == GImGui->FontStack.Size,
					"custom dropdown restores frame, font and colour state whether open or closed");
				require(ids == ImGui::GetCurrentWindow()->IDStack.Size && windows == GImGui->CurrentWindowStack.Size,
					"custom dropdown restores its owner window and ID scope");
			};
			frame(customCombo);
			frame(customCombo);
			click(comboBounds.GetCenter(), customCombo);
			frame(customCombo);
			require(!GImGui->OpenPopupStack.empty(), "custom dropdown opens with a padded hit target");
			key(ImGuiKey_Escape, customCombo);
			require(GImGui->OpenPopupStack.empty(), "custom dropdown closes on Escape");
			openImmediately = true;
			frame(customCombo);
			require(!GImGui->OpenPopupStack.empty(), "editor can open the shared dropdown on entering its mode");
			openImmediately = false;
			key(ImGuiKey_Escape, customCombo);
			comboDisabled = true;
			openImmediately = true;
			frame(customCombo);
			require(GImGui->OpenPopupStack.empty(), "disabled dropdown cannot be opened programmatically");
			openImmediately = false;
			comboPanel = true;
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			for (const bool disableCombo : { false, true }) {
				comboDisabled = disableCombo;
				frame(customCombo);
				frame(customCombo);
			}
			for (const bool useNative : { false, true })
				for (const float themeAlpha : { 0.0f, .25f, .62f, 1.0f })
					for (const float styleAlpha : { 0.0f, .4f, 1.0f })
						for (const bool withPanel : { false, true }) {
							nativeCombo = useNative;
							comboThemeAlpha = themeAlpha;
							comboStyleAlpha = styleAlpha;
							comboPanel = withPanel;
							for (const bool disableCombo : { false, true }) {
								comboDisabled = disableCombo;
								io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
								frame(customCombo);
								frame(customCombo);
								io.AddMousePosEvent(comboBounds.GetCenter().x, comboBounds.GetCenter().y);
								frame(customCombo);
							}
						}
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			for (int warmup = 0; warmup < 3; ++warmup) frame(customCombo);
			checkNativeAllocations = true;
			frame(customCombo);
			const auto nestedDropdown = [&] {
				MenuUI::SectionPanelScope outer;
				MenuUI::SectionHeading("Outer surface");
				const float outerAlpha = MenuUI::SectionPanelScope::BackgroundOpacity();
				ImGui::BeginChild("NestedDropdown", { 0, 250 });
				const SKSE::stl::scope_exit endChild([] { ImGui::EndChild(); });
				require(std::abs(MenuUI::SectionPanelScope::BackgroundOpacity() - outerAlpha) < .008f,
					"child controls include the enclosing section when resolving their background");
				MenuUI::SectionPanelScope inner;
				MenuUI::SectionHeading("Inner surface");
				require(std::abs(MenuUI::SectionPanelScope::BackgroundOpacity() - outerAlpha) < .008f,
					"nested section backgrounds retain the same effective opacity");
				if (auto combo = Util::Widgets::ComboBox("Nested preset", "Natural", 0, true)) {
					require(MenuUI::SectionPanelScope::BackgroundOpacity() == 0,
						"popup surfaces do not inherit their owner's section opacity");
					ImGui::CloseCurrentPopup();
				}
			};
			frame(nestedDropdown);
			frame(nestedDropdown);
		}

		{
			std::string first = "First";
			char second[64] = "Second";
			double entryNumber = .25;
			std::string multiline = "Commands";
			char description[64] = "Description";
			float color3[]{ .1f, .2f, .3f }, color4[]{ .1f, .2f, .3f, 1.f };
			bool entriesDisabled = false;
			float panel = 850;
			ImRect firstBounds, secondBounds;
			const auto entries = [&] {
				ImGui::BeginChild("EntryControls", { panel, 600 });
				const auto endChild = SKSE::stl::scope_exit([] { ImGui::EndChild(); });
				const Util::Widgets::ControlLayout layout;
				Util::DisableGuard guard(entriesDisabled);
				const int styles = GImGui->StyleVarStack.Size, fonts = GImGui->FontStack.Size, ids = ImGui::GetCurrentWindow()->IDStack.Size;
				Util::Widgets::InputTextWithHint("Name", "Type here", &first);
				firstBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				Util::Widgets::InputText("Longer name", second, sizeof(second));
				secondBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				Util::Widgets::InputDouble("Number", &entryNumber, .1);
				Util::Widgets::ColorEdit3("Tint", color3);
				Util::Widgets::ColorEdit4("Tint with alpha", color4);
				Util::Widgets::InputTextMultiline("Commands", &multiline, { 0, 60 });
				Util::Widgets::InputTextMultiline("Description", description, sizeof(description), { 0, 60 });
				const auto bounds = ImGui::GetCurrentWindow()->InnerRect;
				for (const auto& entry : { firstBounds, secondBounds })
					if (!(entry.Min.x >= bounds.Min.x && entry.Max.x <= bounds.Max.x + .1f && entry.GetHeight() >= ImGui::GetFontSize() * 1.95f))
						throw std::runtime_error(std::format("Entry bounds {}..{} height {} panel {}..{} font {}", entry.Min.x, entry.Max.x, entry.GetHeight(), bounds.Min.x, bounds.Max.x, ImGui::GetFontSize()));
				require(std::abs(firstBounds.Max.x - secondBounds.Max.x) < 1, "entry widths align independently of label length");
				require(styles == GImGui->StyleVarStack.Size && fonts == GImGui->FontStack.Size && ids == ImGui::GetCurrentWindow()->IDStack.Size, "text, numeric and color entries restore every shared style and ID scope");
			};
			for (const float entryWidth : { 850.f, 420.f }) {
				panel = entryWidth;
				frame(entries);
				frame(entries);
			}
			click({ firstBounds.Max.x - 20, firstBounds.GetCenter().y }, entries);
			ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
			key(ImGuiKey_A, entries);
			ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
			ImGui::GetIO().AddInputCharactersUTF8("Edited");
			frame(entries);
			key(ImGuiKey_Enter, entries);
			require(first == "Edited" && std::string(second) == "Second", "text entry changes only its own setting");
			entriesDisabled = true;
			click({ secondBounds.Max.x - 20, secondBounds.GetCenter().y }, entries);
			ImGui::GetIO().AddInputCharactersUTF8("Ignored");
			frame(entries);
			require(std::string(second) == "Second", "disabled text fields cannot change settings");
			entriesDisabled = false;
			globals::features::vr.headset = true;
			frame(entries);
			click(Util::controls.at("Enter this number using the headset number pad.").GetCenter(), entries);
			frame(entries);
			require(!GImGui->OpenPopupStack.empty(), "numeric input fields open the shared HMD keypad");
			click(Util::controls.at("Keep the previous value.").GetCenter(), entries);
			require(entryNumber == .25 && GImGui->OpenPopupStack.empty(), "canceling numeric input preserves its value");
			globals::features::vr.headset = false;
		}

		{
			FeatureListRenderer::DrawMenuVisitor warning;
			const auto drawWarning = [&] {
				const auto windows = GImGui->CurrentWindowStack.Size, tables = GImGui->TablesTempDataStacked;
				warning.RenderReactiveConstraintWarningDialog();
				require(windows == GImGui->CurrentWindowStack.Size && tables == GImGui->TablesTempDataStacked, "warning links restore table and popup state before navigating");
			};
			for (const char* target : { "Impacted", "Source" }) {
				g_reactiveWarningShow = true;
				g_reactiveWarningConstraints = { { { "Impacted", "Setting" }, { { { "Source", "Source", "Dependency" } }, false } } };
				for (int settle = 0; settle < 4; ++settle)
					frame(drawWarning);
				const auto link = Util::controls.at(std::format("{}##{}0", target, std::string_view(target) == "Impacted" ? "imp" : "src"));
				click(link.GetCenter(), drawWarning);
				if (!(warning.pendingFeatureSelection == target && !g_reactiveWarningShow && GImGui->OpenPopupStack.empty()))
					throw std::runtime_error(std::format("Warning target {} selected {} show {} popup {} at {},{}", target, warning.pendingFeatureSelection, g_reactiveWarningShow, GImGui->OpenPopupStack.Size, link.GetCenter().x, link.GetCenter().y));
			}
		}

		// Invalid IDs must not change which file owns the footer or release a draft lock.
		MenuUI::StabilizerPage::dirty = false;
		require(CanSelectEditor("profiles"), "profile editor accepts clean navigation");
		MenuUI::StabilizerPage::dirty = true;
		require(!CanSelectEditor("commands") && editorGroup == "profiles", "profile draft blocks other main-file editors");
		require(CanSelectEditor("overview") && editorGroup == "profiles", "overview retains draft owner");
		require(!CanSelectEditor("missing") && editorGroup == "profiles", "unknown direct selection cannot steal draft owner");
		MenuUI::StabilizerPage::dirty = false;
		require(CanSelectEditor("targets"), "clean main-file editor becomes owner");
		MenuUI::StabilizerPage::dirty = true;
		for (const char* section : { "lod", "levels", "commands", "targets" })
			require(CanSelectEditor(section), "main INI sections share one draft");
		require(!CanSelectEditor("locations") && !CanSelectEditor("profiles"), "main draft cannot switch documents");
		require(!CanSelectEditor("missing") && editorGroup == "targets", "invalid main section is rejected");
		MenuUI::StabilizerPage::dirty = false;
		require(CanSelectEditor("locations"), "clean location editor becomes owner");
		MenuUI::StabilizerPage::dirty = true;
		require(!CanSelectEditor("targets") && CanSelectEditor("locations"), "location draft remains visible");
		MenuUI::StabilizerPage::dirty = false;

		{
			auto& state = *globals::state;
			const auto previousState = state;
			const auto previousDefaults = Util::FileHelpers::defaults;
			const auto previousReadResult = Util::FileHelpers::result;
			const auto previousReads = Util::FileHelpers::reads;
			Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
			Util::FileHelpers::defaults = { { "Unavailable feature", { { "detail", 17 } } } };
			state.settings = { { "General", { { "shaders", true } } }, { "Menu", { { "zoom", 1.25 } } },
				{ "SnapshotFeature", { { "Enabled", true } } }, { "Disable at Boot", { { "SnapshotFeature", false } } },
				{ "Performance Profiles", { { "nested", true } } } };
			state.blocked = state.snapshotFailure = false;
			state.applyFailures = 0;
			globals::menu->mutationAllowed = true;
			PerformanceTuningRenderer::measuring = false;
			Feature snapshotFeature;
			snapshotFeature.name = "SnapshotFeature";
			Feature::features = { &snapshotFeature };
			std::string error;
			nlohmann::json snapshot;
			require(state.CaptureSettingsSnapshot(snapshot, error) && snapshot.contains("Unavailable feature") &&
						!snapshot.contains("Performance Profiles") && snapshot["Menu"]["zoom"] == 1.25,
				"full snapshot retains unavailable sections, captures globals and excludes recursive profiles");
			auto desired = snapshot;
			const auto lookLoads = Presets::LookProfiles::Get().loads;
			desired["General"]["shaders"] = false;
			desired["SnapshotFeature"]["Enabled"] = false;
			desired["Disable at Boot"]["SnapshotFeature"] = true;
			desired["Disable at Boot"]["WetnessEffects"] = true;
			desired["Disable at Boot"]["Wetterness"] = false;
			desired["Unavailable feature"]["detail"] = 23;
			require(state.ApplySettingsSnapshot(desired, error) && !snapshotFeature.settings["Enabled"] &&
						state.disabledFeatures[snapshotFeature.name] && !state.settings["General"]["shaders"],
				"full snapshot applies global settings, native feature values and requested startup states");
			require(!state.disabledFeatures.contains("WetnessEffects") && !state.disabledFeatures.at("Wetterness"),
				"A retired boot flag must not disable Wetterness or survive a snapshot restore");
			require(state.appliedPresetSettings["Unavailable feature"]["detail"] == 23 &&
						!state.appliedPresetSettings.contains("Performance Profiles"),
				"applied presets retain unavailable settings for subsequent saves without recursive profiles");
			require(Presets::LookProfiles::Get().loads == lookLoads,
				"feature-only snapshots do not reload old Visuals edits over the requested feature values");
			const auto appliedSnapshot = state.settings;
			auto invalid = desired;
			invalid["Menu"]["zoom"] = "invalid";
			require(!state.ApplySettingsSnapshot(invalid, error) && state.settings == appliedSnapshot,
				"invalid snapshot types reject before any settings mutation");
			snapshotFeature.loadFailures = 1;
			require(!state.ApplySettingsSnapshot(snapshot, error) && state.settings == appliedSnapshot && !snapshotFeature.settings["Enabled"],
				"failed native application rolls back global values and feature values together");
			state.applyFailures = 2;
			require(!state.ApplySettingsSnapshot(snapshot, error) && error.find("restoring previous settings also failed") != error.npos,
				"a failed rollback is reported without claiming restoration");
			state = previousState;
			Util::FileHelpers::defaults = previousDefaults;
			Util::FileHelpers::result = previousReadResult;
			Util::FileHelpers::reads = previousReads;
			Feature::features.clear();
		}

		{
			auto& state = *globals::state;
			const auto oldState = state;
			const auto oldDefaults = Util::FileHelpers::defaults;
			const auto oldRead = Util::FileHelpers::result;
			const auto oldReads = Util::FileHelpers::reads;
			const auto oldHistory = PerformanceTuningRenderer::history;
			Util::FileHelpers::defaults = nlohmann::json::object();
			Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
			state.settings = { { "Menu", { { "ToggleKey", nlohmann::json::array() } } }, { "Disable at Boot", { { "First", false } } } };
			state.appliedPresetSettings = nlohmann::json::object();
			state.blocked = state.snapshotFailure = false;
			state.applyFailures = state.applies = 0;
			PerformanceTuningRenderer::sceneControlled = false;
			Feature first, second;
			first.name = "First";
			second.name = "Second";
			Feature::features = { &first, &second };
			PerformanceTuningRenderer::history = { { "First", "old" }, { "Second", "retained" } };
			std::string error;
			require(state.ApplySettingsSnapshot({ { "First", { { "Enabled", false } } } }, error) && first.loads == 1 && second.loads == 0 && state.applies == 0,
				"single-feature presets must not reload unrelated features or global settings");
			require(!PerformanceTuningRenderer::history.contains("First") && PerformanceTuningRenderer::history["Second"] == "retained",
				"replacing one feature invalidates only that feature's toggle history");
			require(state.ApplySettingsSnapshot({ { "First", { { "Enabled", false } } } }, error) && first.loads == 1,
				"reapplying identical custom settings must avoid native resource reloads");
			const auto keys = nlohmann::json::array({ nlohmann::json{ { "key", 45 } } });
			require(state.ApplySettingsSnapshot({ { "Menu", { { "ToggleKey", keys } } } }, error) && state.settings["Menu"]["ToggleKey"] == keys,
				"full settings snapshots can restore a nonempty shortcut into an empty shortcut list");
			require(!Presets::ValidatePatch({ { "ToggleKey", keys } }, { { "ToggleKey", nlohmann::json::array() } }, error),
				"appearance patches retain their strict collection validation");
			require(!state.ApplySettingsSnapshot({ { "Disable at Boot", { { "Added", true }, { "Invalid", "bad" } } } }, error) && !state.disabledFeatures.contains("Added"),
				"invalid new startup switches cannot leave earlier switches partially applied");
			Presets::LookProfiles::Get().onLoad = [&] { first.settings["Enabled"] = false; second.settings["Enabled"] = false; };
			require(state.ApplySettingsSnapshot({ { "Presets", { { "activePackId", "saved-look" } } }, { "First", { { "Enabled", true } } }, { "Second", { { "Enabled", true } } } }, error) &&
						first.settings["Enabled"] && second.settings["Enabled"],
				"explicit snapshot values win over older personal Look edits");
			require(!Presets::LookProfiles::Get().lastLoadFromSavedSettings,
				"temporary settings snapshots cannot clear pending import feedback");
			Presets::LookProfiles::Get().onLoad = {};
			second.loadFailures = 2;
			require(!state.ApplySettingsSnapshot({ { "First", { { "Enabled", false } } }, { "Second", { { "Enabled", false } } } }, error) &&
						first.settings["Enabled"] && second.settings["Enabled"] && error.find("restoring previous settings also failed") != error.npos,
				"rollback continues restoring other features after one native restoration throws");
			state = oldState;
			Util::FileHelpers::defaults = oldDefaults;
			Util::FileHelpers::result = oldRead;
			Util::FileHelpers::reads = oldReads;
			PerformanceTuningRenderer::history = oldHistory;
			Feature::features.clear();
		}

		{
			using namespace Util::FileHelpers;
			const auto validDefaults = defaults;
			const nlohmann::json before = { { "current", true } };
			auto& state = globals::stateStorage;
			std::string error;
			for (bool measurement : { false, true }) {
				state.blocked = !measurement;
				PerformanceTuningRenderer::measuring = measurement;
				require(!state.RestoreDefaultSettings(error) && !error.empty() && reads == 0 && state.applies == 0, "defaults refuse during save/load and owned measurements before reading or changing state");
			}
			state.blocked = PerformanceTuningRenderer::measuring = false;
			for (auto failure : { JsonFileReadResult::NotFound, JsonFileReadResult::Error }) {
				result = failure;
				require(!state.RestoreDefaultSettings(error) && !error.empty() && state.settings == before && state.applies == 0, "missing or unreadable defaults leave current settings intact");
			}
			result = JsonFileReadResult::Success;
			for (auto invalid : { nlohmann::json::array(), nlohmann::json::object(), nlohmann::json{ { "Menu", false }, { "General", nlohmann::json::object() }, { "Advanced", nlohmann::json::object() } } }) {
				defaults = invalid;
				require(!state.RestoreDefaultSettings(error) && !error.empty() && state.applies == 0, "invalid core defaults fail before applying anything");
			}
			defaults = validDefaults;
			globals::menuStorage.mutationAllowed = false;
			require(!state.RestoreDefaultSettings(error) && state.applies == 0, "baseline capture must succeed before applying defaults");
			globals::menuStorage.mutationAllowed = true;
			state.snapshotFailure = true;
			require(!state.RestoreDefaultSettings(error) && state.applies == 0, "a failed recovery snapshot cannot discard current settings");
			state.snapshotFailure = false;
			state.applyFailures = 1;
			require(!state.RestoreDefaultSettings(error) && state.settings == before && state.applies == 2, "failed defaults application restores the previous runtime settings");
			state.applyFailures = 2;
			require(!state.RestoreDefaultSettings(error) && error.find("could not be recovered") != error.npos, "a recovery failure is explicitly reported");
			const auto beforeAutomatic = state.settings;
			MenuUI::PerformancePage::rejectAutomatic = true;
			require(!state.RestoreDefaultSettings(error) && state.settings == beforeAutomatic, "rejected Automatic defaults roll back all loaded settings");
			MenuUI::PerformancePage::rejectAutomatic = false;
			require(state.RestoreDefaultSettings(error) && error.empty() && state.settings["Menu"]["FirstTimeSetupCompleted"] == true && state.settings["General"] == defaults["General"], "installed defaults apply in memory without reopening onboarding");
			require(globals::menuStorage.mutationBaseline == before, "restoring defaults before opening the UI preserves the original baseline");
			require(state.saves == 0 && state.loads == 0 && globals::menuStorage.dirtyChecks > 0, "restoration preserves saved files and requests a check against the existing dirty baseline");
		}
		{
			for (const char* page : { "Home", "Settings", "DevTools" }) {
				const auto draw = [&] { DrawUiReviewPage(page, true); };
				frame(draw);
				frame(draw);
				require(!MenuUI::SettingsPage::Navigate(page, "performance") && !MenuUI::SettingsPage::Navigate(page, "profiling"), "Home, General and Advanced never register either measurement tool");
				const auto pages = MenuUI::SettingsPage::Describe();
				for (const auto& entry : pages)
					if (entry["page"] == page)
						for (const auto& tab : entry["tabs"])
							require(tab["id"] != "performance" && tab["id"] != "profiling", "DevBench sees no measurement tools on ordinary built-in pages");
			}
			require(MenuUI::SettingsPage::Selected("Home") == "overview", "Home opens its single welcome page");
			require(MenuUI::SettingsPage::Navigate("Home", "welcome"), "legacy welcome links open Home");
			require(MenuUI::SettingsPage::Navigate("Home", "cache") && MenuUI::SettingsPage::Selected("DevTools") == "shaders", "legacy Home cache links route to developer shader settings");
			frame([] { DrawUiReviewPage("Home", true); });
			frame([] { DrawUiReviewPage("Home", true); });
			require(MenuUI::SettingsPage::Selected("Home") == "overview", "cache navigation cannot replace the Home welcome page");
			MenuUI::SettingsPage::Select("Home", "overview");
			for (const bool dirty : { false, true })
				for (const bool error : { false, true })
					for (float font : { 13.0f, 21.0f, 30.0f })
						for (float panelWidth : { 850.0f, 700.0f, 600.0f, 450.0f, 180.0f }) {
							globals::menuStorage.dirty = dirty;
							globals::menuStorage.messageError = error;
							globals::menuStorage.message = error ? "Save failed: example error" : "";
							const char* status = error ? "CSX settings not saved" : dirty ? "Unsaved CSX settings" :
							                                                                "CSX settings saved";
							const std::string statusHelp = std::string(status) + "\n" + (error ? globals::menuStorage.message : dirty ? "Save to keep your current choices." :
																																		"Your choices are up to date.");
							const auto draw = [&] {
								ImGui::PushFont(ImGui::GetFont(), font);
								ImGui::BeginChild("BuiltInFooter", { panelWidth, 500 });
								const auto start = ImGui::GetCursorScreenPos();
								const auto layout = GetSettingsFooterLayout("Home");
								const auto available = ImGui::GetContentRegionAvail().x;
								const auto height = SettingsFooterHeight("Home");
								DrawSettingsFooter("Home");
								const auto statusBounds = Util::controls.at(statusHelp);
								float previousRight = statusBounds.Max.x;
								for (const char* help : { MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Save), MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Load), MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::RestoreDefaults) }) {
									const auto bounds = Util::controls.at(help);
									require(bounds.Min.x > start.x + layout.backgroundLeft && bounds.Max.x < start.x + available, "all footer actions are inset from the aligned outer edges");
									require(bounds.Max.y < start.y + height, "every footer action fits the reserved height");
									require(std::abs(bounds.GetHeight() - SettingsActionButtonHeight()) < .1f, "footer buttons fit inside the shared settings bar height");
									require(std::abs(bounds.GetCenter().y - statusBounds.GetCenter().y) < 1, "saved, unsaved and error statuses stay on the same row as every action");
									require(bounds.Min.x > previousRight, "status and actions never overlap at any supported font or panel width");
									previousRight = bounds.Max.x;
								}
								require(!layout.stacked && layout.actionRows == 1, "CSX footer always reserves one row");
								require(layout.statusLeft > layout.backgroundLeft, "status marker is padded inside the footer");
								if (panelWidth >= font * 25)
									require(layout.statusWidth >= font + SettingsActionTextWidth(status), "normal menu widths preserve the full status label");
								require(std::abs(height - MenuUI::SettingsBarHeight()) < .1f, "footer uses the settings tab bar height");
								ImGui::EndChild();
								ImGui::PopFont();
							};
							frame(draw);
							frame(draw);
						}
			globals::menuStorage.dirty = false;
			globals::menuStorage.ClearSettingsSaveResult();
			const auto drawNarrow = [] {
				ImGui::BeginChild("NarrowFooter", { 180, 500 });
				DrawSettingsFooter("Home");
				ImGui::EndChild();
			};
			frame(drawNarrow);
			frame(drawNarrow);
			const auto savesBefore = globals::stateStorage.saves;
			const auto loadsBefore = globals::stateStorage.loads;
			click(Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Save)).GetCenter(), drawNarrow);
			click(Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Load)).GetCenter(), drawNarrow);
			require(globals::stateStorage.saves == savesBefore + 1 && globals::stateStorage.loads == loadsBefore + 1, "icon actions retain distinct identities and invoke Save and Load once");
			for (const float spacing : { 0.0f, 20.0f, 200.0f }) {
				ImRect statusBounds;
				globals::menuStorage.dirty = true;
				const auto drawLarge = [&] {
					ImGui::PushFont(ImGui::GetFont(), 108);
					ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { spacing, 7 });
					ImGui::BeginChild("LargeFontFooter", { 180, 500 });
					const auto origin = ImGui::GetCursorScreenPos();
					const float available = ImGui::GetContentRegionAvail().x;
					DrawSettingsFooter("Home");
					statusBounds = Util::controls.at("Unsaved CSX settings\nSave to keep your current choices.");
					float previousRight = statusBounds.Max.x;
					for (const auto action : { MenuUI::GlobalSettingsAction::Save, MenuUI::GlobalSettingsAction::Load, MenuUI::GlobalSettingsAction::RestoreDefaults }) {
						const auto bounds = Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(action));
						require(bounds.Min.x >= previousRight - .01f && bounds.Max.x < origin.x + available,
							"large fonts and custom spacing keep every action inside the row without overlapping status");
						previousRight = bounds.Max.x;
					}
					ImGui::EndChild();
					ImGui::PopStyleVar();
					ImGui::PopFont();
				};
				frame(drawLarge);
				frame(drawLarge);
				bool visibleMarker = false;
				const auto markerColor = ImGui::GetColorU32(globals::menuStorage.theme.StatusPalette.Warning);
				const auto white = ImGui::GetIO().Fonts->TexUvWhitePixel;
				for (const auto* list : ImGui::GetDrawData()->CmdLists)
					for (const auto& command : list->CmdBuffer) {
						const ImRect clip({ command.ClipRect.x, command.ClipRect.y }, { command.ClipRect.z, command.ClipRect.w });
						for (unsigned int index = 0; index < command.ElemCount; ++index) {
							const auto& vertex = list->VtxBuffer[command.VtxOffset + list->IdxBuffer[command.IdxOffset + index]];
							visibleMarker |= vertex.col == markerColor && vertex.uv.x == white.x && vertex.uv.y == white.y &&
							                 statusBounds.Contains(vertex.pos) && clip.Contains(vertex.pos);
						}
					}
				require(visibleMarker, "the unsaved status marker remains visible when the full label cannot fit");
			}
			globals::menuStorage.dirty = false;
			const auto draw = [] { DrawSettingsFooter("Home"); };
			frame(draw);
			frame(draw);
			const auto calls = globals::stateStorage.applies;
			click(Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::RestoreDefaults)).GetCenter(), draw);
			frame(draw);
			require(globals::stateStorage.applies == calls + 1, "Home Restore defaults actually invokes the runtime restore once");
			globals::stateStorage.applyFailures = 1;
			click(Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::RestoreDefaults)).GetCenter(), draw);
			require(globals::menuStorage.messageError && !globals::menuStorage.message.empty(), "restoration failures remain visible in the footer");
			globals::menuStorage.ClearSettingsSaveResult();
			frame(draw);
			const std::array actionCentres{
				Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Save)).GetCenter(),
				Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::Load)).GetCenter(),
				Util::controls.at(MenuUI::GetGlobalSettingsActionHelp(MenuUI::GlobalSettingsAction::RestoreDefaults)).GetCenter()
			};
			for (const bool measurement : { false, true }) {
				globals::stateStorage.blocked = !measurement;
				PerformanceTuningRenderer::measuring = measurement;
				const auto previousActions = std::array{ globals::stateStorage.saves, globals::stateStorage.loads, globals::stateStorage.applies };
				for (const auto centre : actionCentres)
					click(centre, draw);
				require(previousActions == std::array{ globals::stateStorage.saves, globals::stateStorage.loads, globals::stateStorage.applies }, "footer cannot persist temporary measurements or mutate settings during a save/load");
			}
			PerformanceTuningRenderer::measuring = false;
			globals::stateStorage.blocked = true;
			globals::stateStorage.startupComplete = false;
			const auto startupActions = std::array{ globals::stateStorage.saves, globals::stateStorage.loads, globals::stateStorage.applies };
			for (const auto centre : actionCentres)
				click(centre, draw);
			require(std::array{ globals::stateStorage.saves, globals::stateStorage.loads, globals::stateStorage.applies } ==
						std::array{ startupActions[0] + 1, startupActions[1], startupActions[2] },
				"startup footer enables Save independently while Load and Defaults stay disabled");
			globals::stateStorage.startupComplete = true;
			globals::stateStorage.blocked = false;
			PerformanceTuningRenderer::measuring = false;
		}
		{
			using Action = MenuUI::GlobalSettingsAction;
			auto& state = globals::stateStorage;
			auto& menu = globals::menuStorage;
			state.blocked = true;
			state.startupComplete = false;
			menu.pendingPreferences = true;
			const auto fullSaves = state.saves;
			const auto preferenceSaves = menu.preferenceSaves;
			Feature startupFeature{ "VR", true };
			state.startupSaveReady = false;
			state.blocked = false;
			require(MenuUI::GetGlobalSettingsActionBlockReason(Action::Save) &&
						MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Save),
				"early and final initialization disable Save even before engine guards update");
			state.startupSaveReady = true;
			state.blocked = true;
			require(!MenuUI::GetGlobalSettingsActionBlockReason(Action::Save) &&
						MenuUI::GetGlobalSettingsActionBlockReason(Action::Load) &&
						MenuUI::GetGlobalSettingsActionBlockReason(Action::RestoreDefaults) &&
						MenuUI::GetGlobalSettingsActionBlockReason(Action::ClearShaderCache) &&
						MenuUI::GetFeatureMutationBlockReason(&startupFeature),
				"startup permits saving while runtime feature and shader mutations remain guarded");
			MenuUI::InvokeGlobalSettingsAction(Action::Save);
			require(menu.preferenceSaves == preferenceSaves && state.saves == fullSaves + 1 && !menu.pendingPreferences,
				"Save during compilation uses the complete settings writer");
			require(!MenuUI::GetGlobalSettingsActionBlockReason(Action::Save), "startup saves do not require a narrow preference patch");
			require(!MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Save) &&
						MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Load) &&
						MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::RestoreDefaults),
				"feature saves remain available independently of reload and defaults");
			require(MenuUI::InvokeFeatureSettingsAction(Action::Save, &startupFeature) && state.savedFeature == &startupFeature,
				"feature footer and automation can save during compilation");
			PerformanceTuningRenderer::measuring = true;
			require(MenuUI::GetGlobalSettingsActionBlockReason(Action::Save), "startup cannot bypass performance ownership");
			PerformanceTuningRenderer::measuring = false;
			state.startupComplete = true;
			menu.pendingPreferences = true;
			MenuUI::InvokeGlobalSettingsAction(Action::Save);
			require(menu.preferenceSaves == preferenceSaves && state.saves == fullSaves + 1 && menu.pendingPreferences,
				"ordinary game save/load retains the pending preference for a safe retry");
			state.blocked = false;
			state.startupDisabled = true;
			require(!MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Save) &&
						MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Load) &&
						MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::RestoreDefaults),
				"loaded features disabled for the next launch can still save their settings");
			state.startupDisabled = false;
			startupFeature.loaded = false;
			require(MenuUI::GetFeatureSettingsActionBlockReason(&startupFeature, Action::Save), "unloaded feature saves remain unavailable");
			require(MenuUI::GetFeatureSettingsActionBlockReason(nullptr, Action::None) &&
						MenuUI::GetFeatureSettingsActionBlockReason(nullptr, Action::ClearShaderCache),
				"unsupported feature actions fail closed");
			menu.pendingPreferences = false;
			state.savedFeature = nullptr;
			menu.ClearSettingsSaveResult();
		}
		{
			for (const bool capturing : { false, true }) {
				globals::shaderCacheStorage.awaiting = !capturing;
				globals::shaderCacheStorage.capturing = capturing;
				const auto before = Util::cacheRequests;
				MenuUI::InvokeGlobalSettingsAction(MenuUI::GlobalSettingsAction::ClearShaderCache);
				require(Util::cacheRequests == before, "cache clear cannot interrupt pending or active capture");
			}
			globals::shaderCacheStorage.awaiting = globals::shaderCacheStorage.capturing = false;
			const auto before = Util::cacheRequests;
			MenuUI::InvokeGlobalSettingsAction(MenuUI::GlobalSettingsAction::ClearShaderCache);
			require(Util::cacheRequests == before + 1, "available cache action opens confirmation");
			float sliderValue = .5f;
			frame([&] {
				ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 64.0f);
				ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 4));
				Util::Widgets::SliderFloat("Large handle", &sliderValue, 0, 1);
				require(ImGui::GetItemRectSize().y >= 64, "large theme handle fits the slider hit area");
				require(ImGui::GetStyle().GrabMinSize == 64 && ImGui::GetStyle().FramePadding.y == 4, "slider restores caller style");
				ImGui::PopStyleVar(2);
			});
		}
		{
			for (const bool enabled : { false, true }) {
				globals::profilerStorage.enabled = enabled;
				const auto before = globals::profilerStorage.requests;
				frame([] { RenderTopPerformanceCounters(); });
				require(globals::profilerStorage.enabled == enabled && !ProfilingRenderer::summaryRequestedCapture, "browsing performance counters must not enable profiling through the summary collector");
				require(globals::profilerStorage.requests == before + (enabled ? 1 : 0), "performance previews capture only when the main profiling switch is on");
			}
			globals::profilerStorage.enabled = false;
			const auto draw = [] { ProfilingRenderer::RenderEnabledControl(); };
			frame(draw);
			frame(draw);
			click(Util::controls.at("Enable runtime CPU and GPU profiling. No restart required.").GetCenter(), draw);
			require(globals::profilerStorage.enabled, "shared profiling switch enables runtime capture");
			PerformanceTuningRenderer::measuring = true;
			click(Util::controls.at("Enable runtime CPU and GPU profiling. No restart required.").GetCenter(), draw);
			require(globals::profilerStorage.enabled, "profiling switch cannot disrupt an owned performance comparison");
			PerformanceTuningRenderer::measuring = false;
			click(Util::controls.at("Enable runtime CPU and GPU profiling. No restart required.").GetCenter(), draw);
			require(!globals::profilerStorage.enabled, "shared profiling switch disables runtime capture");
			globals::profilerStorage.enabled = true;
		}

		for (const auto* page : { "Upscaling", "AdaptiveBrightness" }) {
			Feature headerFeature{ page };
			const auto draw = [&] { PerformanceTuningRenderer::RenderFeaturePerformanceCounters(&headerFeature); };
			const auto closedReads = ProfilingRenderer::summaryReads;
			globals::menuStorage.IsEnabled = false;
			for (int i = 0; i < 1000; ++i)
				draw();
			require(ProfilingRenderer::summaryReads == closedReads, "closed-menu headers return without timing reads or an ImGui frame");
			globals::menuStorage.IsEnabled = true;
			for (const bool enabled : { false, true }) {
				globals::profilerStorage.enabled = enabled;
				const auto requests = globals::profilerStorage.requests;
				const auto reads = ProfilingRenderer::summaryReads;
				frame(draw);
				require(ProfilingRenderer::summaryReads == reads + 1 && !ProfilingRenderer::summaryRequestedCapture && !ProfilingRenderer::summaryIncludedSamples &&
							globals::profilerStorage.requests == requests && globals::profilerStorage.enabled == enabled,
					"feature header reads live timings without sample copies or enabling or requesting profiling");
			}
			const auto reads = ProfilingRenderer::summaryReads;
			headerFeature.supportsMeasurement = false;
			frame(draw);
			require(ProfilingRenderer::summaryReads == reads + 1, "profiling-only feature lost its header counters");
			headerFeature.name = "Screenshot";
			frame(draw);
			headerFeature.name = page;
			headerFeature.supportsMeasurement = true;
			headerFeature.loaded = false;
			frame(draw);
			headerFeature.loaded = true;
			frame([&] {
				ImGui::SetCursorPosY(1500);
				draw();
			});
			require(ProfilingRenderer::summaryReads == reads + 1, "hidden, clipped and unavailable feature counters do not poll");
			for (const float font : { 13.0f, 21.0f }) {
				for (const float panelWidth : { 180.0f, 450.0f, 900.0f }) {
					const auto layout = [&] {
						ImGui::PushFont(ImGui::GetFont(), font);
						ImGui::BeginChild("FeatureHeader", { panelWidth, 350 });
						const auto* window = ImGui::GetCurrentWindow();
						const auto children = window->DC.ChildWindows.Size;
						const auto colors = GImGui->ColorStack.Size, styles = GImGui->StyleVarStack.Size, fonts = GImGui->FontStack.Size;
						ImGui::LogToBuffer();
						draw();
						const std::string text = GImGui->LogBuffer.c_str();
						ImGui::LogFinish();
						require(GImGui->ColorStack.Size == colors && GImGui->StyleVarStack.Size == styles && GImGui->FontStack.Size == fonts,
							"feature header restores font and style stacks");
						require(window->DC.ChildWindows.Size == children && text.find("Live timings") == std::string::npos,
							"inline header has no counter boxes or visibility toggle");
						for (const auto* label : { "FPS", "Frame", "GPU", "CPU" })
							require(text.find(label) != std::string::npos, "all four timings remain visible at narrow and wide sizes");
						require(window->DC.CursorMaxPos.x <= window->InnerRect.Max.x && window->DC.CursorMaxPos.y <= window->InnerRect.Max.y,
							"inline header wraps within its available area");
						ImGui::EndChild();
						ImGui::PopFont();
					};
					frame(layout);
					frame(layout);
				}
			}
		}

		{
			for (const float counterFont : { 13.0f, 21.0f, 32.0f }) {
				for (const auto& values : { std::array{ 106.1f, 9.43f, 8.48f, 4.42f },
						 std::array{ 999.9f, 99.9f, 99.9f, 99.9f }, std::array{ 1.0f, 0.1f, 0.1f, 0.1f },
						 std::array{ 1000.0f, 100.0f, 100.0f, 100.0f } }) {
					const auto drawCounterGroups = [&] {
						ImGui::PushFont(ImGui::GetFont(), counterFont);
						ImGui::BeginChild("CounterGrouping", { 850, 200 });
						const auto layout = LayoutInlineTimings(ImGui::GetContentRegionAvail().x);
						require(layout.columns >= 2 && !layout.stacked, "compact timing groups fit side by side at the tested font sizes");
						const auto origin = ImGui::GetCursorScreenPos();
						ImGui::LogToBuffer();
						for (std::size_t metric = 0; metric < values.size(); ++metric) {
							const ImVec2 position{ origin.x + layout.positions[metric].x, origin.y + layout.positions[metric].y };
							ImGui::SetCursorScreenPos(position);
							auto* draw = ImGui::GetWindowDrawList();
							const int firstVertex = draw->VtxBuffer.Size;
							const float labelRight = position.x + ImGui::CalcTextSize(timingLabels[metric]).x;
							const ImU32 valueColor = ImGui::GetColorU32(Util::Color::PerformanceDelta(-1));
							RenderInlineTiming(metric, values[metric], true, -1, layout);
							const auto groupRight = ImGui::GetItemRectMax().x;
							ImRect number{ { FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX } };
							for (int vertex = firstVertex; vertex < draw->VtxBuffer.Size; ++vertex)
								if (draw->VtxBuffer[vertex].col == valueColor)
									number.Add(draw->VtxBuffer[vertex].pos);
							require(number.GetWidth() > 0 && number.Min.x - labelRight < counterFont * .75f,
								"each timing value stays close to its own label, including short values");
							require(groupRight <= position.x + layout.sizes[metric].x + 1,
								"normal maximum and oversized readings remain inside their reserved metric group");
							if (metric + 1 < values.size() && (metric + 1) % layout.columns != 0)
								require(origin.x + layout.positions[metric + 1].x - groupRight >= counterFont * 1.4f,
									"the gap between metrics is visibly larger than the label-to-value gap");
						}
						const std::string text = GImGui->LogBuffer.c_str();
						ImGui::LogFinish();
						if (values[1] == 9.43f)
							require(text.find("9.4") != text.npos && text.find("9.43") == text.npos,
								"compact header timings use one decimal place");
						ImGui::EndChild();
						ImGui::PopFont();
					};
					frame(drawCounterGroups);
					frame(drawCounterGroups);
				}
			}
		}

		for (const auto& [page, edited] : { std::pair{ "Upscaling", "Upscaling" }, std::pair{ "Visuals", "Water Horizon" }, std::pair{ "Visuals", "Unified Water" } }) {
			Feature feedbackFeature{ page }, editedFeature{ edited }, otherFeedbackFeature{ "Skylighting" };
			g_featureTimingFeedback = {};
			ProfilingRenderer::PerformanceTimingSummary summary;
			summary.vrTiming = true;
			summary.hasFrameSample = summary.hasGameGpuSample = summary.hasGameCpuSample = true;
			summary.frameSampleMs = 10.0f;
			summary.gameGpuSampleMs = 6.0f;
			summary.gameCpuSampleMs = 2.0f;
			std::array<int, 4> directions{};
			const auto observe = [&] {
				++summary.frameCount;
				summary.samplePresentId = summary.sampleFrameCount = summary.frameCount;
				directions = FeatureCounterDirections(&feedbackFeature, summary);
			};
			for (int i = 0; i < 90; ++i)
				frame(observe);
			frame([&] { observe(); RecordFeatureTimingEdit(&editedFeature); });
			summary.frameSampleMs = 8.0f;
			summary.gameGpuSampleMs = 7.0f;
			summary.gameCpuSampleMs = 1.0f;
			for (int i = 0; i < 150; ++i)
				frame(observe);
			require(directions == std::array{ -1, -1, 1, -1 }, "visible feature edits map FPS, Frame, GPU and CPU colours independently");
			summary.openCompositeTiming = true;
			frame(observe);
			require(directions == std::array{ 0, 0, 0, 0 }, "switching VR timing sources discards highlights even when epochs match");
			frame([&] { directions = FeatureCounterDirections(&otherFeedbackFeature, summary); });
			require(directions == std::array{ 0, 0, 0, 0 } && g_featureTimingFeedback.feature == &otherFeedbackFeature,
				"another feature cannot inherit the previous feature's comparison");
			g_featureTimingFeedback = {};
		}

		{
			for (const float font : { 13.0f, 21.0f }) {
				ImRect measure;
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					ImGui::BeginChild("PerformanceNumbers", { 1100, 400 });
					RenderTopPerformanceCounters({});
					RenderMeasureButton(true);
					measure = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
					ImGui::EndChild();
					ImGui::PopFont();
				};
				frame(draw);
				frame(draw);
				int count = 0;
				float rowY = -1;
				for (auto* window : GImGui->Windows) {
					if (!window->Active || std::string_view(window->Name).find("/##Counter_") == std::string_view::npos)
						continue;
					++count;
					if (rowY < 0)
						rowY = window->Pos.y;
					require(std::abs(window->Pos.y - rowY) < .1f, "Frame, GPU, CPU and FPS fit in one row at the requested panel proportions");
					require(window->Pos.y + window->Size.y < measure.Min.y + .1f, "Measure follows the single row of timing numbers");
				}
				require(count == 4 && measure.Max.y < 400, "all four metrics and Measure are visible without scrolling");
			}
		}

		{
			MenuUI::SettingsPage::Select("Settings", "overview");
			for (const float font : { 13.0f, 21.0f }) {
				const auto draw = [&] {
					ImGui::PushFont(ImGui::GetFont(), font);
					ImGui::BeginChild("CompactOverview", { 850, 600 });
					{
						MenuUI::SettingsPage page("Settings", { { "compact", "Coverage", "Configure this step.", "Shared controls" } });
					}
					ImGui::EndChild();
					ImGui::PopFont();
				};
				frame(draw);
				frame(draw);
				const auto compactCard = Util::controls.at("Configure this step.");
				require(std::abs(compactCard.GetHeight() - font * 4.25f) < .1f, "overview cards use the shared compact height without consuming spare vertical space");
			}
		}

		{
			for (const char* page : { "NeuralRendering" })
				for (const float font : { 13.0f, 21.0f }) {
					MenuUI::SettingsPage::Select(page, "overview");
					float tabHeight = 0, footerHeight = 0;
					const auto draw = [&] {
						ImGui::PushFont(ImGui::GetFont(), font);
						ImGui::BeginChild("AlignedFooter", { 850, 650 }, ImGuiChildFlags_Borders);
						ImGui::BeginChild("AlignedBody", { 0, -SettingsFooterHeight(page) - ImGui::GetStyle().ItemSpacing.y });
						DrawUiReviewPage(page, true);
						ImGui::EndChild();
						const auto start = ImGui::GetCursorScreenPos();
						const auto layout = GetSettingsFooterLayout(page);
						const auto right = start.x + ImGui::GetContentRegionAvail().x - layout.backgroundRight;
						DrawSettingsFooter(page);
						tabHeight = Util::controls.at("Start here. Choose a card to open its settings.").GetHeight();
						footerHeight = SettingsFooterHeight(page);
						const auto first = Util::controls.at("Where NR runs");
						const auto last = Util::controls.at("How selected edits are applied");
						require(std::abs(first.Min.x - (start.x + layout.backgroundLeft)) < .1f, "footer left edge follows the first overview card");
						if (std::abs(last.Max.x - right) >= .1f)
							throw std::runtime_error(std::format("Footer right edge mismatch: page {}, font {}, card {}, footer {}", page, font, last.Max.x, right));
						ImGui::EndChild();
						ImGui::PopFont();
					};
					frame(draw);
					frame(draw);
					frame(draw);
					require(tabHeight > 0 && std::abs(footerHeight - tabHeight) < .1f, "footer and rendered navigation tabs have equal heights");
				}
		}

		{
			const char* stage = "Choose appearance and reflections";
			float stageHeight = 0;
			const auto draw = [&] {
				const float font = ImGui::GetFontSize();
				stageHeight = ImGui::GetFont()->CalcTextSizeA(font * 1.25f, FLT_MAX, font * 5.65f, stage).y;
				ImGui::BeginChild("StageRail", { 850, 320 });
				{
					MenuUI::SettingsPage page("Settings", { { "water", "Water", "Water step", {}, true, true, stage }, { "reflection", "Reflections", "Reflection step" },
															  { "depth", "Depth", "Depth step" }, { "foam", "Foam", "Foam step" }, { "waves", "Waves", "Waves step" }, { "lighting", "Lighting", "Lighting step" } });
				}
				ImGui::EndChild();
			};
			MenuUI::SettingsPage::Select("Settings", "overview");
			frame(draw);
			frame(draw);
			require(Util::controls.at("Water step").GetHeight() < stageHeight + ImGui::GetFontSize() * .4f, "long guide labels use their section title without inflating every overview row");
		}

		{
			for (const float font : { 13.0f, 21.0f, 32.0f })
				for (const float panelWidth : { 850.0f, 420.0f, 180.0f, font * 36 + ImGui::GetStyle().WindowPadding.x * 3 + ImGui::GetStyle().ScrollbarSize - 1, font * 36 + ImGui::GetStyle().WindowPadding.x * 3 + ImGui::GetStyle().ScrollbarSize + 1 })
					for (const bool overflow : { false, true }) {
						MenuUI::SettingsPage::Select("DetailFooter", "mode");
						ImRect content;
						float footerLeft = 0, footerRight = 0;
						const auto draw = [&] {
							ImGui::PushFont(ImGui::GetFont(), font);
							ImGui::BeginChild("DetailFooter", { panelWidth, 650 }, ImGuiChildFlags_Borders);
							ImGui::BeginChild("DetailBody", { 0, -SettingsFooterHeight("DetailFooter") - ImGui::GetStyle().ItemSpacing.y });
							{
								MenuUI::SettingsPage page("DetailFooter", { { "mode", "Mode", "Choose a mode." } });
								const MenuUI::Choice choices[]{ { "first", "First", "First description", "Detail edge" } };
								MenuUI::ChoiceCards("DetailChoices", 0, choices);
								content = Util::controls.at("Detail edge");
								const auto* tabBar = GImGui->TabBars.GetByKey(ImGui::GetCurrentWindow()->ParentWindow->GetID("##SetupTabs"));
								require(tabBar && std::abs(content.Min.x - tabBar->BarRect.Min.x) < 1 && std::abs(content.Max.x - tabBar->BarRect.Max.x) < 1,
									"detail content shares both tab-bar edges and its scrollbar gutter");
								auto* draw = ImGui::GetWindowDrawList();
								const int firstVertex = draw->VtxBuffer.Size;
								const auto panelColor = ImGui::GetColorU32(MenuUI::SectionPanelStyle::Background());
								{
									MenuUI::SectionPanelScope panels;
									MenuUI::SectionHeading("Quality");
									ImGui::TextUnformatted("Section controls");
								}
								ImRect surface{ { FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX } };
								for (int index = firstVertex; index < draw->VtxBuffer.Size; ++index)
									if (draw->VtxBuffer[index].col == panelColor)
										surface.Add(draw->VtxBuffer[index].pos);
								require(std::abs(surface.Min.x - content.Min.x) < 1 && std::abs(surface.Max.x - content.Max.x) < 1,
									"section backgrounds align with the navigation and footer at every width");
								if (overflow)
									ImGui::Dummy({ 0, 1000 });
							}
							ImGui::EndChild();
							const auto origin = ImGui::GetCursorScreenPos();
							const auto layout = GetSettingsFooterLayout("DetailFooter");
							footerLeft = origin.x + layout.backgroundLeft;
							footerRight = origin.x + ImGui::GetContentRegionAvail().x - layout.backgroundRight;
							DrawSettingsFooter("DetailFooter");
							ImGui::EndChild();
							ImGui::PopFont();
						};
						for (int settle = 0; settle < 3; ++settle) frame(draw);
						require(std::abs(content.Min.x - footerLeft) < 1, "detail footer starts at its controls, not the overview stage rail");
						require(std::abs(content.Max.x - footerRight) < 1, "detail footer ends at its controls and leaves room for the scrollbar");
					}
		}

		int saves = 0, discards = 0, applies = 0;
		MenuUI::SettingsFooter footer{
			true, false, "Unsaved INI changes", "VRFpsStabilizer.ini",
			{ MenuUI::SettingsAction{ "Save & Apply", "Save INI help", true, [&] { ++saves; }, nullptr, "Save" },
				{ "Discard edits", "Discard INI help", true, [&] { ++discards; }, "Discard this draft?", "Discard" },
				{ "Apply saved INI", "Apply INI help", false, [&] { ++applies; }, nullptr, "Apply" } }
		};
		float footerWidth = 850;
		auto drawFooter = [&] {
			ImGui::BeginChild("Footer", { footerWidth, 500 });
			const auto layout = GetSettingsFooterLayout("External", &footer);
			const float height = SettingsFooterHeight("External", &footer);
			const float top = ImGui::GetCursorScreenPos().y;
			const auto styles = GImGui->StyleVarStack.Size;
			const auto colors = GImGui->ColorStack.Size;
			const auto fonts = GImGui->FontStack.Size;
			const auto ids = ImGui::GetCurrentWindow()->IDStack.Size;
			DrawSettingsFooter("External", {}, &footer);
			for (const char* help : { "Save INI help", "Discard INI help", "Apply INI help" }) {
				const auto bounds = Util::controls.at(help);
				const auto region = ImGui::GetCurrentWindow()->InnerRect;
				require(bounds.Min.x >= region.Min.x && bounds.Max.x <= region.Max.x + .1f, "footer action stays within its panel");
				require(bounds.Max.y < top + height, "footer reserves every action row");
			}
			if (footerWidth < 250)
				require(layout.actionRows > 1, "small footer wraps actions instead of clipping them");
			require(styles == GImGui->StyleVarStack.Size && colors == GImGui->ColorStack.Size && fonts == GImGui->FontStack.Size && ids == ImGui::GetCurrentWindow()->IDStack.Size,
				"footer restores ImGui styles, fonts and IDs");
			ImGui::EndChild();
		};
		for (float panelWidth : { 850.0f, 450.0f, 180.0f }) {
			footerWidth = panelWidth;
			frame(drawFooter);
			frame(drawFooter);
		}
		footerWidth = 850;
		frame(drawFooter);
		click(Util::controls.at("Save INI help").GetCenter(), drawFooter);
		require(saves == 1, "external save invokes only its own persistence callback");
		click(Util::controls.at("Apply INI help").GetCenter(), drawFooter);
		require(applies == 0, "disabled external action cannot mutate settings");
		click(Util::controls.at("Discard INI help").GetCenter(), drawFooter);
		frame(drawFooter);
		require(discards == 0 && !GImGui->OpenPopupStack.empty(), "destructive draft read requires confirmation");
		footer.actions[1].enabled = false;
		click(Util::controls.at("Popup last control").GetCenter(), drawFooter);
		require(discards == 0 && GImGui->OpenPopupStack.empty(), "pending reload cannot trap a disabled confirmation modal");

		{
			const auto duplicateTitle = [] {
				MenuUI::SettingsPage page("DuplicateTitle", { { "targets", "Performance", "Frame targets" } });
			};
			frame(duplicateTitle);
			frame(duplicateTitle);
			for (const char* id : { "targets", "performance", "targets" }) {
				require(MenuUI::SettingsPage::Navigate("DuplicateTitle", id), "same-title tabs have valid independent destinations");
				frame(duplicateTitle);
				frame(duplicateTitle);
				require(MenuUI::SettingsPage::Selected("DuplicateTitle") == id, "same-title tabs preserve destination identity");
			}
		}

		for (const float font : { 13.0f, 21.0f }) {
			for (const float panel : { 850.0f, 420.0f }) {
				for (const auto& route : uiReviewRoutes) {
					bool conditional = true;
					float panelHeight = 600;
					const auto draw = [&] {
						ImGui::PushFont(ImGui::GetFont(), font);
						ImGui::BeginChild("RegisteredPage", { panel, panelHeight });
						DrawUiReviewPage(route.page, conditional);
						ImGui::EndChild();
						ImGui::PopFont();
					};
					MenuUI::SettingsPage::Select(route.page, "overview");
					frame(draw);
					frame(draw);
					require(MenuUI::SettingsPage::Navigate(route.page, route.section), "every registered detail route is reachable");
					frame(draw);
					frame(draw);
					if (MenuUI::SettingsPage::Selected(route.page) != route.section)
						throw std::runtime_error(std::format("Route {}/{} selected {} at font {} and width {}", route.page, route.section, MenuUI::SettingsPage::Selected(route.page), font, panel));
					panelHeight = 360;
					for (int settle = 0; settle < 3; ++settle) frame(draw);
					const auto back = Util::controls.at("Start here. Choose a card to open its settings.");
					require(back.Min.x >= 0 && back.Max.x <= panel + 10, "Overview tab stays inside wide and narrow panels");
					require(back.Min.y >= 8 && back.Max.y <= panelHeight + 8, "pinned Overview tab remains visible when a production panel becomes shorter");
					click(back.GetCenter(), draw);
					frame(draw);
					frame(draw);
					if (MenuUI::SettingsPage::Selected(route.page) != "overview")
						throw std::runtime_error(std::format("Overview tab {}/{} at font {}, width {}, bounds ({}, {})-({}, {})", route.page, route.section, font, panel, back.Min.x, back.Min.y, back.Max.x, back.Max.y));
					if (route.conditional) {
						conditional = false;
						frame(draw);
						require(!MenuUI::SettingsPage::Navigate(route.page, route.section), "unavailable runtime sections cannot be selected");
					}
				}
			}
		}
		std::cout << "Checked " << std::size(uiReviewRoutes) << " production section routes at two widths and two font sizes\n";

		{
			FoliageLighting foliage;
			for (const bool enabled : { false, true }) {
				foliage.enabled = enabled;
				for (const bool pbr : { false, true }) {
					pbrAvailable = pbr;
					for (const char* section : { "overview", "trees", "grass" }) {
						MenuUI::SettingsPage::Select("FoliageLighting", section);
						const auto draw = [&] {
							Util::DisableGuard outerDisabled(true);
							const auto disabledDepth = GImGui->DisabledStackSize;
							const auto styleDepth = GImGui->StyleVarStack.Size;
							foliage.DrawSettings();
							require(GImGui->DisabledStackSize == disabledDepth && GImGui->StyleVarStack.Size == styleDepth,
								"foliage pages must preserve enclosing disabled and style scopes");
						};
						frame(draw);
						frame(draw);
					}
				}
			}
			SubsurfaceScattering skin;
			skin.settings.SSMode = 0;
			MenuUI::SettingsPage::Select("SubsurfaceScattering", "profiles");
			const auto draw = [&] { skin.DrawSettings(); };
			frame(draw);
			frame(draw);
			std::string log;
			frame([&] {
				ImGui::LogToBuffer();
				skin.DrawSettings();
				log = GImGui->LogBuffer.c_str();
				ImGui::LogFinish();
			});
			for (const char* label : { "Strength", "Falloff" }) {
				const auto first = log.find(label);
				require(first != log.npos && log.find(label, first + 1) != log.npos,
					"both skin profiles keep colour controls visible while kernel updates are pending");
			}
			unsigned int toggle = 256;
			ImRect toggleBounds;
			const auto drawToggle = [&] {
				Util::UIntCheckbox("Uint control", toggle);
				toggleBounds = { ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
			};
			frame(drawToggle);
			frame(drawToggle);
			require(toggle == 1, "integer-backed toggles normalize the full value");
			click(toggleBounds.GetCenter(), drawToggle);
			require(toggle == 0, "integer-backed toggles can clear values outside the low byte");
		}

		{
			AdvancedSkinFixture::Skin skin;
			json baseline;
			skin.SaveSettings(baseline);
			for (const bool enabled : { false, true }) {
				skin.settings.EnableSkin = enabled;
				for (const bool effects : { false, true }) {
					skin.settings.EnableSkinDetail = skin.settings.UseSSS = effects;
					skin.wetnessActive = effects;
					for (const char* section : { "overview", "lighting", "detail", "transmission", "wetness" }) {
						MenuUI::SettingsPage::Select("Skin", section);
						std::string text;
						const auto draw = [&] {
							shadowControls.clear();
							ImGui::LogToBuffer();
							skin.DrawSettings();
							text = GImGui->LogBuffer.c_str();
							ImGui::LogFinish();
						};
						frame(draw);
						frame(draw);
						require(text.find("Enable Advanced Skin") == text.npos, "Advanced Skin master control belongs only in the shared header");
						for (const auto& field : AdvancedSkinFixture::Numbers) {
							if (std::string_view(section) != field.section)
								continue;
							const auto& control = shadowControls.at(field.label);
							const std::string_view path(field.path);
							const bool inactive = !enabled || (!effects && (std::string_view(section) == "detail" ||
																			   std::string_view(section) == "wetness" || path == "/Translucency" || path == "/sssWidth"));
							require(control.disabled == inactive, "Advanced Skin controls respect master and effect availability without disabling diffusion with transmission");
							require(control.minimum == field.minimum && control.maximum == field.maximum, "Advanced Skin numeric controls retain validated ranges");
							require(field.help && *field.help, "Advanced Skin controls explain their effect in tooltips");
						}
					}
				}
			}
			skin.LoadSettings(baseline);
			skin.settings.F0 = .05f;
			skin.settings.WetParams.x = 128;
			const auto captured = skin.CapturePerformanceSettingsState();
			skin.RestoreDefaultSettings();
			skin.RestorePerformanceToggleState(captured);
			require(skin.settings.F0 == .05f && skin.settings.WetParams.x == 128, "Advanced Skin tuning rollback preserves appearance and wetness");
			skin.RestorePerformanceToggleState(false);
			require(!skin.settings.EnableSkin && skin.settings.F0 == .05f, "Advanced Skin master switch preserves personal tuning");
			json invalid{ { "WetParams", { 1, 2 } } };
			bool rejected = false;
			try {
				skin.LoadSettings(invalid);
			} catch (const std::exception&) {
				rejected = true;
			}
			require(rejected && skin.settings.F0 == .05f, "Invalid Advanced Skin settings cannot partially replace current values");
		}

		{
			PerformanceResults::View view;
			json record = json::parse(R"({"schema":1,"id":"test-1","started":"test","kind":"quick_scan","status":"complete","context":{"runtime":"VR","timingDefinitions":2},"settings":{},"results":[{"id":"test","label":"Saved feature","metrics":{"gpu":{"unit":"ms","value":0.0},"cpu":{"unit":"ms","value":null}}}]})");
			view.first = std::make_shared<const json>(record);
			const auto draw = [&] { MenuUI::PerformanceResultsPage::DrawResults(view); };
			frame(draw);
			frame(draw);
			std::string text;
			frame([&] {
				ImGui::LogToBuffer();
				draw();
				text = GImGui->LogBuffer.c_str();
				ImGui::LogFinish();
			});
			require(text.find("Scan results") != text.npos && text.find("Saved feature") != text.npos &&
						text.find("0.000") != text.npos && text.find("--") != text.npos,
				"history UI distinguishes true zero from unavailable self-time");
			record["results"][0]["metrics"]["gpu"]["value"] = 2.5;
			view.second = std::make_shared<const json>(record);
			frame(draw);
			frame([&] {
				ImGui::LogToBuffer();
				draw();
				text = GImGui->LogBuffer.c_str();
				ImGui::LogFinish();
			});
			require(text.find("Difference") != text.npos && text.find("2.500") != text.npos, "saved-run comparison renders measured difference");
			record["kind"] = "feature_comparison";
			view.second = std::make_shared<const json>(record);
			frame(draw);
			require(!PerformanceResults::Compare(*view.first, *view.second)["compatible"].get<bool>(), "UI comparison retains semantics guard");
		}
		ImGui::DestroyContext();
		std::cout << "Settings navigation and numeric interaction checks passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
