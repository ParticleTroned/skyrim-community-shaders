#pragma once

#include "FeatureCategories.h"
#include "FeatureConstraints.h"
#include "FeatureVersions.h"
#ifdef TRACY_ENABLE
#	include <Tracy/Tracy.hpp>
#	include <Tracy/TracyD3D11.hpp>
#	include <algorithm>
#	include <cstring>
#	include <initializer_list>
#	include <span>
#	include <string_view>
#endif

namespace RE
{
	class TESWeather;
}

struct Feature
{
	// For global settings search
	struct SettingSearchEntry
	{
		std::string label;
		std::string description;
		std::function<void()> focusCallback;  // Called to focus/highlight this setting in the UI
		std::string featureName;              // For display context
	};
	// Override in features to expose settings for search
	virtual std::vector<SettingSearchEntry> GetSettingsSearchEntries() { return {}; }

	// Nexus Mods base URL for Skyrim Special Edition
	static constexpr std::string_view NEXUS_BASE_URL = "https://www.nexusmods.com/skyrimspecialedition/mods/";
	bool loaded = false;
	std::string version;
	std::string failedLoadedMessage;
	/** @brief Explains an expected mod-conflict disable separately from load failures. */
	std::string conflictMessage;

	virtual std::string GetName() = 0;
	virtual std::string GetShortName() = 0;
	virtual std::string GetDisplayName() { return GetName(); }
	virtual std::string_view GetSettingsBannerAssetPath() const { return {}; }
	virtual std::string GetFeatureModLink() { return ""; }
	virtual std::string_view GetShaderDefineName() { return ""; }
	virtual std::vector<std::pair<std::string_view, std::string_view>> GetShaderDefineOptions() { return {}; }

protected:
	// Helper method to construct Nexus Mods URL from mod ID
	static std::string MakeNexusModURL(std::string_view modId) noexcept
	{
		std::string url;
		url.reserve(NEXUS_BASE_URL.size() + modId.size());
		url.append(NEXUS_BASE_URL);
		url.append(modId);
		return url;
	}

public:
	virtual bool HasShaderDefine(RE::BSShader::Type) { return false; }
	/**
	 * Whether the feature supports VR.
	 *
	 * \return true if VR supported; else false
	 */
	virtual bool SupportsVR() { return false; }

	/** Built-in systems load with CSX and have no separate feature INI or cache metadata. */
	virtual bool HasFeaturePackage() const { return true; }

	/**
	 * Whether the feature is a CORE feature
	 * This will place it under "Core Features" in UI
	 * If "CORE" file is present in the root of the feature folder,
	 * it will be merged into the main CSX zip file and automatically considered core
	 */
	virtual bool IsCore() const
	{
		return FeatureVersions::FEATURE_CORE_NAMES.contains(const_cast<Feature*>(this)->GetShortName());
	}

	/**
	 * Get the category for UI grouping (e.g., "Terrain", "Lighting", "Characters", etc.)
	 * Core features will be distributed to their respective categories
	 */
	virtual std::string_view GetCategory() const { return FeatureCategories::kOther; }

	/**
	 * Whether the feature will show up in the GUI menu
	 */
	virtual bool IsInMenu() const { return true; }

	/**
	 * Whether a successfully loaded feature was intentionally disabled because an optional
	 * runtime dependency is absent. Cache validation uses this to distinguish that expected
	 * transition from a missing or failed feature package.
	 */
	virtual bool IsRuntimeDisabledByMissingDependency() const { return false; }

	/**
	 * Whether the feature should be hidden from user-facing feature lists.
	 */
	virtual bool IsHiddenFromUserView() const { return false; }

	/**
	 * Whether to print the INI version missing message when this feature is unloaded
	 */
	virtual bool DrawFailLoadMessage() const { return true; }

	/**
	 * Get feature summary and key features for hover tooltip and unloaded UI
	 *
	 * \return Pair containing feature summary description and vector of key feature bullet points
	 */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() { return {}; }
	virtual void SetupResources() {}
	// Lightweight opt-in for render-target relatches; avoid disk/world discovery
	// here. State publishes the new render-target resource generation only after
	// this callback has returned for every loaded feature and Deferred setup has
	// completed. Features own any intentional disabled/degraded resource state.
	virtual void SetupRenderTargetResources() {}
	virtual void Reset() {}
	struct SettingsHeaderStatus
	{
		std::string_view label = "Ready";
		bool needsAttention = false;
		std::string message;
		bool pendingChange = false;  // Awaiting application or restart, rather than a failure.
	};
	/** Feature-specific readiness and its visible explanation; appearance belongs to the shared header. */
	virtual SettingsHeaderStatus GetSettingsHeaderStatus() const
	{
		if (IsRuntimeDisabledByMissingDependency())
			return { "Dependency required", true, "A required companion plugin is unavailable. Enable or install it and restart the game." };
		if (SupportsPerformanceCostMeasurement()) {
			if (!IsPerformanceToggleEnabled())
				return { "Off", true, "This feature is turned off. Use Enabled to turn it on; your settings are preserved." };
			if (!IsPerformanceCostMeasurementReady())
				return { "Waiting", true, GetPerformanceCostMeasurementWaitText(), true };
		}
		return {};
	}
	/** Uses the existing runtime toggle, retaining the feature's enabled configuration. */
	virtual void DrawSettingsEnabledControl();
	/** Requested master state for dependent controls; mixed-feature pages gate their own sections. */
	virtual bool AreSettingsEnabled() const { return !SupportsPerformanceProfileToggle() || IsPerformanceToggleEnabled(); }
	/** Shared context shown inside tab content; master switches belong in DrawSettingsEnabledControl(). */
	virtual void DrawSettingsHeaderControls() {}
	/** Additional context shown in the settings footer's status tooltip. */
	virtual std::string_view GetSettingsFooterText() const { return {}; }
	/** Rejects invalid drafts before writing settings; snapshots still include them for dirty tracking. */
	virtual void ValidateSettingsForSave(const json&) const {}
	virtual void DrawSettings();
	/** Named quality presets shared by tuning and Performance profiles. */
	virtual std::vector<std::string> GetPerformancePresetNames() const { return {}; }
	virtual std::string GetPerformancePresetName() const { return {}; }
	virtual bool ApplyPerformancePreset(std::string_view) { return false; }
	/** Constrain an automatic selection to the feature's explicit resource preferences. */
	virtual std::string_view ResolveAutomaticPerformancePreset(std::string_view name) const { return name; }
	virtual bool HasPerformanceSettings() const { return false; }
	virtual void DrawPerformanceSettings(bool a_advanced) { (void)a_advanced; }
	virtual json CapturePerformanceSettingsState() const { return CapturePerformanceCostMeasurementState(); }
	virtual bool SupportsPerformanceCostMeasurement() const { return false; }
	/** The feature's Enabled setting can be stored in a preset without requiring timing instrumentation. */
	virtual bool SupportsPerformanceProfileToggle() const { return SupportsPerformanceCostMeasurement(); }
	/** Non-null shows a read-only Included Features tile using the requested on/off state. */
	virtual const char* GetPerformanceProfileReadOnlyReason() const { return nullptr; }
	/** Session conflicts prevent preset changes without invalidating portable settings. */
	virtual const char* GetPresetConflictReason() const { return conflictMessage.empty() ? nullptr : conflictMessage.c_str(); }
	/** Returns the requested on/off state, including features inactive in the current scene. */
	virtual bool IsPerformanceToggleEnabled() const { return IsPerformanceCostMeasurementEnabled(); }
	/** Applies the persistent runtime control used by the compact tuning overview. */
	virtual void SetPerformanceToggleEnabled(bool a_enabled) { SetPerformanceCostMeasurementEnabled(a_enabled); }
	/** Returns why automatic settings currently own the overview toggle, or null when editable. */
	virtual const char* GetPerformanceToggleBlockReason() const { return nullptr; }
	/** Restores an overview toggle without losing the feature's detailed enabled configuration. */
	virtual void RestorePerformanceToggleState(const json& a_state) { RestorePerformanceCostMeasurementState(a_state); }
	virtual bool IsPerformanceCostMeasurementEnabled() const { return false; }
	virtual bool UsesTotalPerformanceCostMeasurement() const { return false; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) { (void)a_enabled; }
	virtual bool IsPerformanceCostMeasurementReady() const { return true; }
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** @brief Rejects captured comparison states that cannot take effect without restarting. */
	virtual const char* GetPerformanceComparisonBlockReason(const json&) const { return nullptr; }
#endif
	virtual const char* GetPerformanceCostMeasurementWaitText() const { return "Waiting for settings to apply"; }
	virtual double GetPerformanceCostMeasurementSettleSeconds(bool a_targetEnabled) const
	{
		(void)a_targetEnabled;
		return 2.0;
	}
	virtual bool RequiresMenuCloseForPerformanceCostMeasurement(bool a_targetEnabled) const
	{
		(void)a_targetEnabled;
		return false;
	}
	virtual bool RequiresMenuCloseForPerformanceCostMeasurementRestore(const json& a_state) const
	{
		(void)a_state;
		return false;
	}
	virtual uint32_t GetPerformanceCostMeasurementMenuCloseWaitMs() const { return 5000u; }
	virtual json CapturePerformanceCostMeasurementState() const { return IsPerformanceToggleEnabled(); }
	virtual void RestorePerformanceCostMeasurementState(const json& a_state)
	{
		if (a_state.is_boolean())
			SetPerformanceCostMeasurementEnabled(a_state.get<bool>());
	}
	virtual void DrawUnloadedUI();
	/** @brief Disables this feature for a detected conflict without changing load-failure or boot settings. */
	void DisableForConflict(std::string_view a_conflict);

	virtual void ReflectionsPrepass() {};
	virtual void Prepass() {}
	virtual void EarlyPrepass() {}

	/**
	 * @brief Called during disk-cache shader loading to generate additional shader permutations.
	 *
	 * Invoked once per BSShader load when the shader cache is in disk-cache mode.
	 * Features can override this to inject custom permutation descriptors into the
	 * shader cache so feature-specific technique variants are compiled and stored.
	 */
	virtual void GenerateShaderPermutations(RE::BSShader*) {}

	virtual void Load() {}  // Called during SKSE Load - earliest hook point only for critical hooks like d3d
	virtual void DataLoaded() {}
	virtual void PostPostLoad() {}

	void Load(json& o_json);
	void Save(json& o_json);

	virtual void SaveSettings(json&) {}
	/** Serializes persistent values without reloading features or retaining transient scene/weather values. */
	void SaveBaseSettings(json& settings);
	virtual void LoadSettings(json&) {}
	// Called only after the user settings file has been written successfully.
	virtual void OnSettingsSaved() {}

	virtual bool HasFeatureSettings() const { return true; }
	virtual void RestoreDefaultSettings() {}
	/** @brief Reset missing or invalid feature settings without replacing separately loaded settings. */
	virtual void RestoreDefaultSettingsForLoad() { RestoreDefaultSettings(); }
	virtual bool ToggleAtBootSetting();

	/**
	 * @brief Reapplies override settings for this feature if available
	 * @return True if overrides were found and applied, false otherwise
	 */
	virtual bool ReapplyOverrideSettings();

	/**
	 * Weather analysis configuration for features that want to provide weather analysis.
	 * If sectionName is empty, the feature will not appear in weather analysis UI.
	 * Features should populate this struct to opt-in to weather analysis display.
	 */
	struct WeatherAnalysisConfig
	{
		std::string sectionName;             // Display name for the collapsible section (empty = no weather analysis)
		std::function<void()> drawFunction;  // Custom draw function for weather analysis content

		// Constructor for easy initialization
		WeatherAnalysisConfig() = default;
		WeatherAnalysisConfig(const std::string& name, std::function<void()> drawFunc) :
			sectionName(name), drawFunction(std::move(drawFunc)) {}
	};

	/**
	 * Get weather analysis configuration for this feature.
	 * Returns empty sectionName by default (no weather analysis).
	 * Features should override this to provide their weather analysis section name and draw function.
	 */
	virtual WeatherAnalysisConfig GetWeatherAnalysisConfig() const { return {}; }

	/**
	 * @brief Called during feature initialization to register weather-controllable variables
	 * Features should register their weather variables here using the WeatherVariables::GlobalWeatherRegistry
	 * The weather system will automatically handle save/load/lerp for all registered variables
	 */
	virtual void RegisterWeatherVariables() {}
	virtual void NormalizeWeatherSettings(json&) {}
	/** Publishes resolved transition inputs after interpolation; null weather pointers release ownership. */
	virtual void OnWeatherTransitionUpdated(RE::TESWeather*, RE::TESWeather*, const json&) {}
	/** Keeps new weather overrides sparse when unset values form a neutral adjustment layer. */
	virtual bool UsesNeutralWeatherAdjustments() const { return false; }

	/**
	 * @brief Returns constraints this feature imposes on other features' settings
	 *
	 * Features override this to declare runtime incompatibilities with other features.
	 * The constraint system will automatically:
	 * - Force the target setting to the specified value
	 * - Disable the UI control for the constrained setting
	 * - Show a tooltip explaining which features caused the constraint
	 *
	 * @return Vector of constraints this feature currently imposes (empty if none)
	 */
	virtual std::vector<FeatureConstraints::Constraint> GetActiveConstraints() const { return {}; }

	virtual bool ValidateCache(CSimpleIniA& a_ini);
	virtual void WriteDiskCacheInfo(CSimpleIniA& a_ini);
	/**
	 * Explicit cache contract for non-HLSL changes that alter this feature's
	 * compiled shader inputs, bindings, or resource layout. Release versions are
	 * provenance only; override this with a stable value and bump it only when
	 * already-compiled blobs for this feature must be discarded.
	 */
	virtual std::string_view GetShaderCacheAbiVersion()
	{
		return GetShaderDefineName().empty() ? std::string_view{} : std::string_view{ "1" };
	}
	virtual void ClearShaderCache() {}
	/** @brief Invalidates this feature's shader cache during a scene-scoped clear.
	 *  Features may override this when they can avoid an eager full-cache rebuild. */
	virtual void ClearShaderCacheScoped() { ClearShaderCache(); }

	static const std::vector<Feature*>& GetFeatureList();

	/**
	 * @brief Finds a loaded feature by its short name.
	 *
	 * @param shortName The short name to search for.
	 * @return Pointer to the feature if found and loaded, nullptr otherwise.
	 */
	static Feature* FindFeatureByShortName(const std::string& shortName);

	/**
	 * @brief Finds a registered feature without runtime or loaded-state filtering.
	 * @param shortName Feature short name to find.
	 * @return Registered feature, or nullptr when the name is unknown.
	 */
	static Feature* FindRegisteredFeatureByShortName(const std::string& shortName);

	/**
	 * @brief Gets sorted short names of all loaded features that appear in the menu.
	 *
	 * @return Sorted vector of short name strings.
	 */
	static std::vector<std::string> GetLoadedFeatureNames();

	// Feature utility functions
	/**
	 * @brief Gets the minimum required version for a feature.
	 *
	 * This function looks up the minimum required version for a feature
	 * from FeatureVersions::FEATURE_MINIMAL_VERSIONS and returns it as a
	 * formatted string. Returns "unknown" if the feature is not found.
	 *
	 * @param shortName The short name of the feature.
	 * @return The formatted minimum required version string, or "unknown" if not found.
	 */
	static std::string GetFeatureRequiredVersion(const std::string& shortName);

	/**
	 * @brief Checks if a feature has a minimum required version defined.
	 *
	 * This function checks if a feature exists in the FeatureVersions::FEATURE_MINIMAL_VERSIONS
	 * map and optionally returns the version.
	 *
	 * @param shortName The short name of the feature.
	 * @param outVersion Pointer to REL::Version to store the version if found (optional).
	 * @return True if the feature is found, false otherwise.
	 */
	static bool IsFeatureKnown(const std::string& shortName, REL::Version* outVersion = nullptr);

	// Called once from State after TracyD3D11Context is created so ForEachLoadedFeature
	// can emit GPU timer zones without pulling in State headers here.
#ifdef TRACY_ENABLE
	inline static TracyD3D11Ctx s_tracyCtx = nullptr;
	static void SetTracyCtx(TracyD3D11Ctx ctx) noexcept { s_tracyCtx = ctx; }

	/** @brief Writes a terminated "<shortName>::<method>" label without allocating, truncating to fit a nonempty buffer. */
	static const char* FormatZoneName(std::span<char> a_buffer, std::string_view a_shortName, std::string_view a_method) noexcept
	{
		if (a_buffer.empty())
			return a_buffer.data();

		std::size_t length = 0;
		for (const auto part : { a_shortName, std::string_view("::"), a_method }) {
			const auto count = std::min(part.size(), a_buffer.size() - 1 - length);
			if (count != 0)
				std::memcpy(a_buffer.data() + length, part.data(), count);
			length += count;
		}
		a_buffer[length] = '\0';
		return a_buffer.data();
	}
#endif

	/**
	 * @brief Invoke each loaded feature with bounded zone labels when Tracy is compiled in.
	 * @param methodName Method label for CPU and optional GPU profiling zones.
	 * @param callback Callable receiving each loaded Feature*.
	 * @param emitGpuZone Include a GPU zone when a Tracy D3D11 context is available.
	 */
	template <typename Func>
	static inline void ForEachLoadedFeature(std::string_view methodName, Func&& callback, bool emitGpuZone = false)
	{
		for (auto* feature : GetFeatureList()) {
			if (feature->loaded) {
#ifdef TRACY_ENABLE
				if (TracyIsConnected) {
					char zoneNameBuffer[128];
					const auto* zoneName = FormatZoneName(zoneNameBuffer, feature->GetShortName(), methodName);
					ZoneTransientN(___tracy_feature_zone, zoneName, true);
					if (emitGpuZone) {
						TracyD3D11ZoneTransientS(s_tracyCtx, ___tracy_d3d11_feature_zone, zoneName, 0, s_tracyCtx != nullptr);
						callback(feature);
					} else {
						callback(feature);
					}
				} else {
					callback(feature);
				}
#else
				callback(feature);
#endif
			}
		}
	}
};
