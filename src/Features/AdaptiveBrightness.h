#pragma once

#include "GrassPlacementSettings.h"
#include "RE/N/NiColor.h"
#include "WeatherColorGrading.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "AdaptiveBalanceDepthOfField.h"
#include "AdaptiveBalanceGodraySettings.h"
#include "Bloom.h"
#include "Buffer.h"
#include "ImageSpaceTint.h"
#include "LinearLighting.h"
#include "SharedLighting.h"
#include "WaterAppearance.h"

namespace WeatherVariables
{
	class FeatureWeatherRegistry;
}

namespace RE
{
	class BGSLocation;
	class Sky;
	class TESForm;
	class TESWorldSpace;
}

struct AdaptiveBrightness : Feature
{
	static constexpr std::string_view kFeatureName = "Visuals";
	static constexpr std::string_view kFeatureShortName = "AdaptiveBrightness";
	static constexpr std::string_view kFeatureDisplayName = kFeatureName;

	static AdaptiveBrightness* GetSingleton()
	{
		static AdaptiveBrightness singleton;
		return &singleton;
	}

	virtual inline std::string GetName() override { return std::string(kFeatureName); }
	virtual inline std::string GetShortName() override { return std::string(kFeatureShortName); }
	virtual inline std::string GetDisplayName() override { return std::string(kFeatureDisplayName); }
	virtual inline std::string_view GetShaderDefineName() override { return "ADAPTIVE_BALANCE"; }
	std::string_view GetShaderCacheAbiVersion() override { return "4"; }
	virtual bool HasShaderDefine(RE::BSShader::Type a_shaderType) override
	{
		return a_shaderType == RE::BSShader::Type::Lighting ||
		       a_shaderType == RE::BSShader::Type::Water ||
		       a_shaderType == RE::BSShader::Type::Grass ||
		       a_shaderType == RE::BSShader::Type::ImageSpace;
	}
	virtual inline bool IsCore() const override { return true; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Balances scene lighting, atmosphere and bloom by weather, location and exterior time of day.",
			{ "Separate exterior day and night balance profiles",
				"Blended per-weather lighting, colour, bloom and water adjustments",
				"Separate interior, dungeon, and dwelling profiles",
				"Hierarchical worldspace, region, city, location, and cell profiles with COC codes",
				"Unified global and per-profile Lighting, Color, Bloom, Water, and wind adjustment layers",
				"Optional global image-space tint amount and colour override",
				"Global scene and underwater depth of field with independent underwater fog blur correction" }
		};
	}

	virtual bool SupportsVR() override { return true; }
	virtual void DrawSettingsHeaderControls() override;

	enum class Profile : uint32_t
	{
		ExteriorDay,
		ExteriorNight,
		Interior,
		Dungeon,
		Dwelling,
		Count
	};

	static constexpr std::size_t kProfileCount = static_cast<std::size_t>(Profile::Count);
	static constexpr float kMoonReflectionStrengthMin = 0.0f;
	static constexpr float kMoonReflectionStrengthMax = 2.0f;
	static constexpr float kMoonReflectionStrengthDefault = 1.0f;

	struct WaterWindSettings
	{
		bool overrideEnabled = false;
		bool enabled = false;
		float calmWaveMultiplier = 1.0f;
		float strongWindWaveMultiplier = 1.0f;
	};

	struct ProfileSettings
	{
		float brightness = 1.0f;
		float contrast = 1.0f;
		float saturation = 1.0f;
		bool advanced = false;
		bool bloomAdvanced = false;
		bool waterAdvanced = false;

		float skyBrightnessMult = 1.0f;
		float skySaturation = 1.0f;
		float cloudBrightnessMult = 1.0f;
		float cloudSaturation = 1.0f;
		float fogIntensity = 1.0f;
		float sunGlareIntensity = 1.0f;
		float effectBrightness = 1.0f;
		float skyStaticBrightness = 1.0f;
		float skyStaticTransparency = 0.0f;
		float directionalLightMult = 1.0f;
		float pointLightMult = 1.0f;
		float pointLightSaturation = 1.0f;
		float pointLightCurve = 1.0f;
		float fireIntensity = 1.0f;
		float fireSaturation = 1.0f;
		float fireCurve = 1.0f;
		float linearPointLightMult = 1.0f;
		float spotlightMult = 1.0f;
		float linearSpotlightMult = 1.0f;
		float omnidirectionalBulbMult = 1.0f;
		float linearOmnidirectionalBulbMult = 1.0f;
		float ambientMult = 1.0f;
		float emitColorMult = 1.0f;
		float glowmapMult = 1.0f;
		float effectLightingMult = 1.0f;

		float skyGammaOffset = 0.0f;
		float cloudGammaOffset = 0.0f;
		float fogGammaOffset = 0.0f;
		float fogAlphaGammaOffset = 0.0f;
		float waterGammaOffset = 0.0f;
		float vlGammaOffset = 0.0f;

		Bloom::Profile bloom;
		Bloom::PresetSlots bloomPresets;
		WaterAppearance::Profile water;
		WaterWindSettings waterWind;
		GrassPlacement::Settings grassPlacement;
		AdaptiveBalanceAppearanceSettings appearance;

		static ProfileSettings AdjustmentDefaults();
		static ProfileSettings GlobalDefaults();
		/** Neutral weather layer with detailed lighting adjustments available. */
		static ProfileSettings WeatherDefaults();
	};

	struct LocationOverride
	{
		std::string key;
		std::string name;
		std::string type = "Location";
		std::string cocCode;
		ProfileSettings profile;
		bool layered = false;
		json skyLighting = json::object();
	};

	struct LocationOverrideTarget
	{
		std::string key;
		std::string name;
		std::string type;
		std::string cocCode;
		Profile defaultProfile = Profile::Interior;
	};

	struct CurrentLocationOverrideTargets
	{
		std::optional<LocationOverrideTarget> worldspace;
		std::optional<LocationOverrideTarget> region;
		std::optional<LocationOverrideTarget> city;
		std::optional<LocationOverrideTarget> location;
		std::optional<LocationOverrideTarget> cell;
	};

	struct Settings
	{
		bool enabled = true;
		bool bloomEnabled = true;
		bool useAmbientEffectLighting = false;
		float godrayFinalBrightness = AdaptiveBalanceGodray::kDefault;  // Legacy preset/API storage; no rendering effect.
		float volumetricClarity = AdaptiveBalanceGodray::kClarityDefault;
		AdaptiveBalanceGodray::Profiles godrays;
		float moonReflectionStrength = kMoonReflectionStrengthDefault;
		float dayStartHour = 9.0f;
		float nightStartHour = 21.0f;
		float transitionHours = 1.0f;
		ProfileSettings globalProfile = ProfileSettings::GlobalDefaults();
		AdaptiveBalanceDepthOfField::Settings depthOfField;
		ImageSpaceTint::Settings imageSpaceTint;
		std::array<ProfileSettings, kProfileCount> profiles{};
		std::vector<LocationOverride> locationOverrides;
	} settings;

	// Weather transitions own this neutral adjustment layer independently of saved base profiles.
	ProfileSettings weatherProfile = ProfileSettings::WeatherDefaults();

	struct alignas(16) PerFrameData
	{
		float skyBrightness;
		float directionalLightMult;
		float pointLightMult;
		float linearPointLightMult;
		float spotlightMult;
		float linearSpotlightMult;
		float omnidirectionalBulbMult;
		float linearOmnidirectionalBulbMult;
		float skySaturation;
		float ambientMult;
		float contrast;
		float saturation;
		float cloudBrightness;
		float cloudSaturation;
		float fogIntensity;
		float sunGlareIntensity;
		uint32_t useAmbientEffectLighting;
		float skyStaticTransparency;
		float effectBrightness;
		float skyStaticBrightness;
		float pointLightSaturation;
		float fireIntensity;
		float fireSaturation;
		float fireCurve;
		float pointLightCurve;
		float moonReflectionStrength;
		float pointLightCurvePadding[2];
		AdaptiveBalanceAppearanceSettings appearance;
		float3 imageSpaceTintColor;
		// Negative amount preserves the engine's current weather/interior tint.
		float imageSpaceTintAmount;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrameData);
	static_assert(sizeof(PerFrameData) == 480);
	static_assert(offsetof(PerFrameData, appearance) == 112);
	static_assert(offsetof(PerFrameData, imageSpaceTintColor) == 464);
	static_assert(offsetof(PerFrameData, imageSpaceTintAmount) == 476);
	static_assert(offsetof(PerFrameData, skySaturation) == 32);
	static_assert(offsetof(PerFrameData, ambientMult) == 36);
	static_assert(offsetof(PerFrameData, contrast) == 40);
	static_assert(offsetof(PerFrameData, saturation) == 44);
	static_assert(offsetof(PerFrameData, cloudBrightness) == 48);
	static_assert(offsetof(PerFrameData, fogIntensity) == 56);
	static_assert(offsetof(PerFrameData, useAmbientEffectLighting) == 64);
	static_assert(offsetof(PerFrameData, skyStaticTransparency) == 68);
	static_assert(offsetof(PerFrameData, effectBrightness) == 72);
	static_assert(offsetof(PerFrameData, skyStaticBrightness) == 76);
	static_assert(offsetof(PerFrameData, pointLightSaturation) == 80);
	static_assert(offsetof(PerFrameData, fireIntensity) == 84);
	static_assert(offsetof(PerFrameData, fireSaturation) == 88);
	static_assert(offsetof(PerFrameData, fireCurve) == 92);
	static_assert(offsetof(PerFrameData, pointLightCurve) == 96);
	static_assert(offsetof(PerFrameData, moonReflectionStrength) == 100);

	struct alignas(16) VanillaPointLightData
	{
		uint32_t pointLightFlags[8];
	};
	STATIC_ASSERT_ALIGNAS_16(VanillaPointLightData);
	static_assert(sizeof(VanillaPointLightData) == 32);

	static constexpr uint32_t kLightingPointLightCBRegister = 3;
	static constexpr uint32_t kWaterPointLightCBRegister = 7;

	ConstantBuffer* vanillaPointLightCB = nullptr;

	struct EffectiveLinearLightingSettings
	{
		LinearLighting::Settings settings;
		bool hasColorAdjustments = false;
	};

	static constexpr std::size_t kInvalidLocationOverrideIndex = static_cast<std::size_t>(-1);

	struct LocationLayerCache
	{
		uint32_t worldspaceFormID = 0;
		uint32_t locationFormID = 0;
		uint32_t cellFormID = 0;
		uint64_t lookupVersion = 0;
		std::vector<const LocationOverride*> layers;
		bool valid = false;
	};

	enum class ContextProfileScope : std::size_t
	{
		Worldspace,
		Region,
		City,
		Count
	};

	struct ProfileTabSyncState
	{
		std::string key;
		bool initialized = false;
		int lastDrawFrame = -1;
	};

	enum class ContextSection
	{
		Profiles,
		Locations
	};

	std::string selectedLocationOverrideKey;
	std::atomic_bool locationTeleportPending{ false };
	std::atomic<const char*> locationTeleportStatus{ nullptr };
	std::string locationOverrideEditKey;
	std::optional<ProfileSettings> locationOverrideEditProfile;
	json locationOverrideEditSkyLighting = json::object();
	ProfileTabSyncState profileTabSyncState{};
	std::string contextSectionSyncKey;
	bool contextSectionSyncInitialized = false;
	int contextSectionLastDrawFrame = -1;
	mutable std::unordered_map<std::string, std::size_t> locationOverrideLookup;
	mutable LocationLayerCache locationLayerCache;
	std::atomic_uint64_t grassPlacementRevision{ 1 };
	mutable uint64_t locationOverrideLookupVersion = 0;
	mutable bool locationOverrideLookupDirty = true;
	mutable float smoothedWaterWindSpeed = 0.0f;
	mutable uint32_t smoothedWaterWindFrame = 0;
	mutable bool waterWindSmoothingInitialized = false;
	mutable bool commonBufferNeedsVanillaPointLights = false;
	bool performanceCostMeasurementEnabled = true;
	bool weatherColorHookInstalled = false;

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Keeps the overview toggle independent of scene activity and resource readiness. */
	bool IsPerformanceToggleEnabled() const override { return settings.enabled; }
	bool AreSettingsEnabled() const override { return true; }  // Water surface controls have independent ownership.
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return IsRuntimeEnabled(); }
	virtual bool UsesTotalPerformanceCostMeasurement() const override { return true; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Persists the native master switch without using the temporary measurement bypass. */
	void SetPerformanceToggleEnabled(bool a_enabled) override { SetEnabled(a_enabled); }
	/** Restores both the native switch and temporary bypass after an overview toggle or comparison. */
	void RestorePerformanceCostMeasurementState(const json& a_state) override;
	virtual bool IsPerformanceCostMeasurementReady() const override { return IsRuntimeAvailable(); }
	virtual const char* GetPerformanceCostMeasurementWaitText() const override { return "Waiting for a gameplay cell"; }

	virtual void LoadSettings(json& o_json) override;
	/** Registers exterior adjustment values with the weather editor and weather automation API. */
	void RegisterWeatherVariables() override;
	/** Publishes a consistent pair of CPU weather-colour inputs for the sky update. */
	void OnWeatherTransitionUpdated(RE::TESWeather* source, RE::TESWeather* target, const json& targetSettings) override;
	bool UsesNeutralWeatherAdjustments() const override { return true; }
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	virtual void SetupResources() override;
	virtual void ClearShaderCache() override;
	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;

	bool IsRuntimeAvailable() const;
	/// Enables only Adaptive Balance adjustments; independent renderer features retain their state.
	void SetEnabled(bool a_enabled);
	bool IsRuntimeEnabled() const;
	/** Invalidate the placement snapshot after publishing global or location edits. */
	void NotifyGrassPlacementChanged() { grassPlacementRevision.fetch_add(1, std::memory_order_release); }
	uint64_t GetGrassPlacementRevision() const { return grassPlacementRevision.load(std::memory_order_acquire); }
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Inspect or edit a global/location placement layer without persisting it. */
	json GrassPlacementControls(const json& request);
	/** Inspects or replaces optional sky lighting values for a saved location. */
	json LocationSkyLightingControls(const json& request);
#endif
	void DrawGrassPlacementSettings(GrassPlacement::Settings& placement);
	/** Return smooth volumetric haze suppression, or zero while Adaptive Balance is bypassed. */
	float GetEffectiveVolumetricClarity() const;
	/** Compose context and profile godray tuning, or return neutral while disabled. */
	VolumetricLightingTuning::Profile GetEffectiveGodrayProfile(bool a_interior) const;
	/** Resolves the exterior night specular multiplier; neutral indoors and while bypassed. */
	float GetEffectiveMoonReflectionStrength() const;
	/** Resolves shared lighting and refreshes its matching per-draw point-light requirement. */
	PerFrameData GetCommonBufferData() const;
	/** Uses the latest shared-lighting buffer state without recomposing profiles for each draw. */
	bool NeedsVanillaPointLightData() const;
	void UpdateVanillaPointLightData(RE::BSRenderPass* a_pass, uint32_t a_lightCount, uint32_t a_bufferRegister);
	EffectiveLinearLightingSettings GetEffectiveLinearLightingSettings(
		const LinearLighting::Settings& a_linearLightingSettings,
		bool a_linearLightingEnabled) const;
	SharedLightingSettings GetEffectiveSharedLightingSettings() const;
	Bloom::Settings GetEffectiveBloomSettings() const;
	WaterAppearance::Settings GetEffectiveWaterAppearanceSettings() const;

	struct ActiveProfileBlend
	{
		const ProfileSettings* from = nullptr;
		const ProfileSettings* to = nullptr;
		float factor = 0.0f;
	};

	/** Returns the weather adjustment layer only for an exterior scene with active weather. */
	const ProfileSettings* GetActiveWeatherProfile() const;

	LinearLighting::Settings GetNeutralLinearLightingSettings() const;
	LinearLighting::Settings ApplyProfile(const LinearLighting::Settings& a_base, const ProfileSettings& a_profile) const;
	LinearLighting::Settings LerpSettings(const LinearLighting::Settings& a_a, const LinearLighting::Settings& a_b, float a_t) const;
	SharedLightingSettings ApplyProfile(const SharedLightingSettings& a_base, const ProfileSettings& a_profile) const;
	SharedLightingSettings LerpSettings(const SharedLightingSettings& a_a, const SharedLightingSettings& a_b, float a_t) const;
	Bloom::Profile ApplyProfile(const Bloom::Profile& a_base, const ProfileSettings& a_profile) const;
	WaterAppearance::Profile ApplyProfile(const WaterAppearance::Profile& a_base, const ProfileSettings& a_profile) const;
	WaterWindSettings ApplyProfile(const WaterWindSettings& a_base, const ProfileSettings& a_profile) const;
	float GetSmoothedWaterWindSpeed() const;
	void ResetWaterWindSmoothing() const;
	ActiveProfileBlend GetActiveProfileBlend() const;
	const std::vector<const LocationOverride*>& GetActiveLocationLayers() const;
	Profile GetInteriorProfile() const;
	Profile GetCurrentProfileForUI() const;
	const LocationOverride* GetActiveLocationOverride() const;
	const LocationOverride* GetActiveWorldspaceOverride() const;
	std::optional<ContextProfileScope> GetCurrentContextOverrideScope(const LocationOverride* a_locationOverride) const;
	float GetExteriorNightFactor() const;
	std::string GetContextLabel() const;
	static const char* GetProfileName(Profile a_profile);
	std::optional<Profile> SyncSelectedProfileTabToContext();
	std::optional<ContextSection> SyncContextSection();
	void DrawExteriorTimeSettings();
	void DrawProfile(Profile a_profile, bool a_allowEdits = true);
	void DrawLocationOverrideProfileEditor(
		LocationOverride& a_locationOverride,
		const char* a_sectionTitle,
		bool a_showAdvancedControls,
		bool a_allowEdits,
		const char* a_saveLabel,
		bool a_closeWhenFinished);
	void DrawCurrentContextProfileControls(
		ContextProfileScope a_scope,
		bool a_showAdvancedControls,
		bool a_allowEdits);
	void DrawPresetShortcut();
	void DrawProfileSettings(
		ProfileSettings& a_profile,
		const char* a_sectionTitle = "Profile Values",
		bool a_showAdvancedControls = true,
		bool a_allowEdits = true,
		bool a_locationLayer = false);
	void DrawProfileControls(
		ProfileSettings& a_profile,
		const char* a_tabBarID,
		bool a_showAdvancedControls,
		bool a_globalLayer,
		bool a_allowEdits,
		bool a_locationLayer = false);
	void DrawGlobalSettings(bool a_showAdvancedControls);
	void DrawLightingSettings(ProfileSettings& a_profile, bool a_showAdvancedControls, bool a_globalLayer);
	/// Draws whole-scene grading controls independent of detailed lighting adjustments.
	void DrawColorSettings(ProfileSettings& a_profile);
	void DrawGodraySettings();
	void DrawBloomSettings(ProfileSettings& a_profile, bool a_showAdvancedControls, bool a_globalLayer);
	/** Identifies the edited layer and whether the current scene uses its saved values. */
	void DrawProfileLayerStatus(const ProfileSettings& a_profile, bool a_globalLayer) const;
	void DrawWaterSettings(ProfileSettings& a_profile, bool a_showAdvancedControls, bool a_globalLayer, bool a_allowEdits);
	void DrawWaterWindSettings(ProfileSettings& a_profile, bool a_globalLayer);
	void DrawPresets();
	void DrawLocationOverrides(bool a_includePresetControls = true, bool a_showAdvancedControls = true, bool a_allowEdits = true);
	/** Snapshots shared travel restrictions once per UI table or automation listing. */
	const char* GetLocationTeleportBlockReason() const;
	/** Validates a saved COC destination against a shared travel-readiness snapshot. */
	static const char* GetLocationTeleportError(const LocationOverride& a_override, const char* a_blockReason);
	/** Queues the saved override's COC command on the game thread; success means queued. */
	bool TeleportToLocationOverride(const std::string& a_key, std::string& a_error);
	void SaveCurrentLocationOverride(const LocationOverrideTarget& a_target);
	void ClearLocationOverrideSelection();
	void InvalidateProfileTabSync();
	void ResetLocationOverrideEdit();
	ProfileSettings* GetLocationOverrideEditProfile(LocationOverride& a_locationOverride);
	/** Converts legacy full/base/place exports without changing live settings. */
	bool ReadLegacyVisuals(const std::filesystem::path& source, json& values, std::string& error) const;
	/** Migrates feature settings before appearance filtering, using the native load policy. */
	static json MigrateProfileSettings(const json& values);
	CurrentLocationOverrideTargets GetCurrentLocationOverrideTargets() const;
	const LocationOverride* GetInheritedLocationOverride(const LocationOverrideTarget& a_target) const;
	LocationOverride* FindLocationOverride(const std::string& a_key);
	const LocationOverride* FindLocationOverride(const std::string& a_key) const;
	std::size_t FindLocationOverrideIndexByKey(const std::string& a_key) const;
	std::size_t FindLocationOverrideIndexByForm(const RE::TESForm* a_form) const;
	std::size_t ResolveWorldspaceHierarchyOverrideIndex(const RE::TESWorldSpace* a_worldspace) const;
	std::size_t ResolveLocationHierarchyOverrideIndex(const RE::BGSLocation* a_location) const;
	void NormalizeLocationOverrides();
	/** Stages saved sky values for the shared location-rule evaluator. */
	void SyncLocationSkyLighting();
	/** Edits optional absolute values; absent fields inherit the broader scene. */
	void DrawLocationSkyLighting(json& values, bool allowEdits);
	void MarkLocationOverrideLookupDirty();
	void EnsureLocationOverrideLookup() const;

	struct Hooks;

private:
	using WeatherColorLayer = std::array<WeatherColorGrading::Grade, 5>;
	static constexpr std::size_t kWeatherColorVariableCount = 11;
	struct WeatherColorEndpoints
	{
		RE::TESWeather* source = nullptr;
		RE::TESWeather* target = nullptr;
		WeatherColorLayer from{};
		WeatherColorLayer to{};
	};
	std::vector<std::function<void(const json&, WeatherColorLayer&, WeatherColorLayer&)>> weatherColorReaders;
	mutable std::mutex weatherColorMutex;
	WeatherColorEndpoints weatherColorEndpoints;
	bool weatherColorPublicationFailed = false;
	void RegisterWeatherColorReaders(WeatherVariables::FeatureWeatherRegistry& registry);
	SharedLightingSettings GetEffectiveSharedLightingSettingsForWeather(std::optional<const ProfileSettings*> weather) const;
	std::optional<std::array<RE::NiColor, 5>> GetCorrectedWeatherColors(RE::Sky* sky, const SharedLightingSettings& lighting) const;
};
