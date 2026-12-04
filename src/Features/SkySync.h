#pragma once
#include "Presets/LocationSkyLighting.h"
#include "RE/B/BSMultiBoundNode.h"
#include "RE/B/BSVolumetricLightingRenderData.h"
#include "RE/M/Moon.h"
#include "RE/N/NiColor.h"
#include "RE/N/NiDirectionalLight.h"
#include "RE/N/NiSmartPointer.h"
#include "WeatherColorAdjustment.h"
#include <array>
#include <mutex>

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace RE
{
	class Setting;
}

struct SkySync : Feature
{
public:
	static constexpr float DefaultHorizonFadeHours = 0.7f;
	static constexpr float MaxHorizonFadeHours = Presets::LocationSkyLighting::MaxHorizonFadeHours;
	static constexpr float MaxShadowElevation = Presets::LocationSkyLighting::MaxShadowElevation;
	static constexpr size_t MaxDisabledWorldspaces = 128;
	static constexpr size_t MaxWorldspaceEditorIDLength = 256;

	virtual inline std::string GetName() override { return "Sky Sync"; }
	virtual inline std::string GetShortName() override { return "SkySync"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSky; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Aligns lighting and shadows with the sun and moons.",
			{ "Fixes the mismatch between the positions of the sun and moons and the lighting direction",
				"Includes a configurable alternative sun path for more realistic and dramatic lighting",
				"Smoothly switches the light source between the sun and moons based on visibility",
				"Moon light source can be switched between Masser, Secunda, or the brightest",
				"Automatic calculation of moon lighting intensity based on moon phase",
				"Fixes the sun appearing higher on the horizon when the player gains altitude" }
		};
	}

	struct Settings
	{
		bool Enabled = true;
		bool UseAlternateSunPath = REL::Module::IsVR();
		bool EnableSunLensFlare = true;
		int32_t MoonLightSource = 0;
		int32_t SunPath = 0;
		float CustomAngle = -35.0f;
		float SunriseBeginOffset = 0.0f;
		float SunriseEndOffset = 0.0f;
		float SunsetBeginOffset = 0.0f;
		float SunsetEndOffset = 0.0f;
		float MinShadowElevation = REL::Module::IsVR() ? 0.25f : 7.0f;
		bool DimSunlightUnderHorizon = true;
		float HorizonFadeHours = DefaultHorizonFadeHours;
		float HorizonFadeElevation = 7.0f;
		float HorizonElevation = -1.0f;
		float ShadowTransitionDuration = 300.0f;
		bool DimVolumetricLighting = true;
		float NewMoonIntensity = 0.05f;
		float CrescentMoonIntensity = 0.25f;
		float FullMoonIntensity = 1.0f;
		std::vector<std::string> DisabledWorldspaces = { "Blackreach", "AlftandWorld", "Sovngarde", "DLC01SoulCairn", "DLC01Boneyard", "DLC2ApocryphaWorld" };
	};

	Settings settings;

	/** Supports a cost comparison through the existing in-game enable toggle. */
	bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Returns the requested state without changing the feature's configuration. */
	bool IsPerformanceCostMeasurementEnabled() const override { return settings.Enabled; }
	/** Uses the same runtime enable path as the feature's settings panel. */
	void SetPerformanceCostMeasurementEnabled(bool a_enabled) override { settings.Enabled = a_enabled; }

	virtual void DrawSettings() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual bool IsCore() const override { return true; }
	virtual bool SupportsVR() override { return true; }
	float GetVolumetricLightingIntensityFactor() const;
	/** Stages bounded sunlight dimming settings for the next sky update. */
	bool SetSunlightDimming(bool enabled, float fadeHours);
	/** Returns the direct-light brightness factor applied on the last sky update. */
	float GetSunlightDimmingFactor() const { return sunlightDimmingFactor; }
	/** Stages a bounded, case-insensitive exclusion list; invalid input preserves the previous list. */
	bool SetDisabledWorldspaces(const json& a_worldspaces);
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Reports configured exclusions and the last sky-update decision, including pending changes. */
	json GetWorldspaceStatus() const;
	/** Reports effective sky controls and the last computed lighting state. */
	json GetLightingStatus() const;
#endif

	/** @brief Returns the active caster's world-space direction before elevation limits, or nullopt when inactive or invalid. */
	std::optional<RE::NiPoint3> GetCelestialLightDirection() const;

	/** Restores owned colours before the engine refreshes the sky. */
	void BeforeWeatherColors(RE::Sky* sky);
	/** Reconstructs night lighting and preserves lightning before Visuals grading. */
	void AfterWeatherColors(RE::Sky* sky);
	/** Atomically validates a partial settings edit on the owning game thread. */
	bool SetLightingSettings(const json& patch, std::string& error);
	struct LightingState
	{
		bool active = false;
		float lightNight = 0.0f;
		float moonNight = 0.0f;
		float volumetricNight = 0.0f;
		float moonShare = 0.0f;
		float volumetricFactor = 1.0f;
		std::optional<RE::NiPoint3> celestialDirection;
		uint64_t transitionGeneration = 0;
	};
	/** Returns one coherent game-thread publication for render-thread consumers. */
	LightingState GetLightingState() const;
	/** Returns the share of the active celestial light supplied by the moons. */
	std::optional<float> GetMoonLightWeight() const;
	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;

	struct Sky_Update
	{
		static void thunk(RE::Sky* sky, float deltaTime);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Moon_Update
	{
		static void thunk(RE::Moon* moon, RE::Sky* sky, float deltaTime);
		static inline REL::Relocation<decltype(thunk)> func;
	};

private:
	enum class CellFlagExt : uint16_t
	{
		kSunlightShadows = 1 << 15,
	};

	enum class MoonLightSource : uint8_t
	{
		Brightest,
		Masser,
		Secunda,
		Count
	};

	enum class Caster : uint8_t
	{
		Sun,
		Masser,
		Secunda,
		Zenith
	};

	enum class SunPath : uint8_t
	{
		Southern,
		Northern,
		Vanilla,
		Custom,
		Count
	};

	const char* MoonLightSourceNames[static_cast<uint8_t>(MoonLightSource::Count)] = { "Brightest", "Masser", "Secunda" };
	const char* SunPathNames[static_cast<uint8_t>(SunPath::Count)] = { "Southern Sky", "Northern Sky", "Vanilla", "Custom" };

	struct ClimateTimings
	{
		float sunriseBegin;
		float sunrise;
		float sunriseEnd;
		float sunsetBegin;
		float sunset;
		float sunsetEnd;
		float weatherSunriseBegin;
		float weatherSunriseMiddle;
		float weatherSunsetMiddle;
		float weatherSunsetEnd;

		bool Update(const RE::TESClimate* climate);
	};

	struct ShadowFader
	{
		RE::NiPoint3 currentDir = { 0.0f, 0.0f, 1.0f };
		RE::NiPoint3 startDir = { 0.0f, 0.0f, 1.0f };
		RE::NiPoint3 dimDir = { 0.0f, 0.0f, 1.0f };        // direction whose elevation drives the horizon dim
		RE::NiPoint3 celestialDir = { 0.0f, 0.0f, 1.0f };  // blended direction of the casters before shadow elevation limits
		RE::NiPoint3 startCelestialDir = { 0.0f, 0.0f, 1.0f };
		float3 lightWeights = { 1.0f, 0.0f, 0.0f };  // sun, Masser, Secunda
		float3 startLightWeights = { 1.0f, 0.0f, 0.0f };
		Caster target = Caster::Sun;
		Caster source = Caster::Sun;  // target before the current transition
		float fadeTimer = 0.0f;
		float immediateTransitionRemaining = 0.0f;
		bool transitioning = false;
		float intensityFactor = 1.0f;  // scales directional light and VL while the caster changes
		float startIntensityFactor = 1.0f;
		float casterFade = 1.0f;  // additionally scales directional light and VL, fading them out towards the zenith fallback
		float startCasterFade = 1.0f;

		/** @brief Fraction of the current transition completed, 0 to 1. */
		float Progress(float fadeDuration) const { return fadeDuration > 0.0f ? fadeTimer / fadeDuration : 1.0f; }

		void Update(const RE::Sky* sky, RE::NiPoint3 dirs[], float intensities[], float fadeDuration, float fadeAdvance, bool a_immediateTransition);
		static void SetLighting(const RE::Sky* sky, RE::NiPoint3 dir);
		static void SetDirection(RE::NiPoint3& dir, float headingRadians, float elevRadians);
		static void SetElevation(RE::NiPoint3& dir, float elevRadians);
		static void ClampDirection(RE::NiPoint3& dir);
		static float ComputeAlignmentFactor(const RE::NiPoint3& current, const RE::NiPoint3& target);
		void Reset();
	};

	static constexpr float SunHorizonDistance = 280.0f;
	static constexpr float SunPeakDistance = 400.0f;
	static constexpr float SouthernSunAngle = 90.0f - 35.0f;
	static constexpr float NorthernSunAngle = 90.0f + 35.0f;
	static constexpr float VanillaSunAngle = 90.0f + 5.0f;
	static constexpr float SecondsPerGameHour = 3600.0f;
	static constexpr float AlignmentFadeStartAngle = 2.0f;
	static constexpr float AlignmentFadeEndAngle = 15.0f;
	static constexpr float DefaultSunAlphaTransTime = 2.0f;
	static constexpr float AlternateSunHorizonOffsetHours = 0.25f;
	static constexpr float MaxHorizonFadeElevation = 45.0f;
	static constexpr float MinHorizonElevation = -10.0f;
	static constexpr float HoursPerDay = 24.0f;
	static constexpr float VanillaSunOffsetY = 25.0f;  // Sun::Update's fixed sideways offset of the sun's arc
	static constexpr int SunCrossingSearchIterations = 16;
	static constexpr float SunDiscFadeStartElevation = -2.0f;  // relative to the effective horizon
	static constexpr float SunDiscFadeElevation = 2.0f;
	static constexpr float SunGlareScale = 1.0f / 255.0f;  // Sun::Update's weather sun glare byte to alpha
	static constexpr RE::NiPoint3 ZenithDirection{ 0.0f, 0.0f, 1.0f };
	static constexpr size_t BodyCount = static_cast<size_t>(Caster::Zenith);  // the sun and both moons

	static constexpr float RenderDistance = 325000.0f;
	inline static RE::NiPoint3* gSunPosition = nullptr;
	inline static RE::BSVolumetricLightingRenderData* gVolumetricLighting = nullptr;
	inline static RE::Setting* gSunAlphaTransTime = nullptr;
	inline static RE::Setting* gWeatherFlashDirectional = nullptr;
	bool moonAndStarsLoaded = false;
	RE::TESObjectCELL* currentCell = nullptr;
	bool currentCellInterior = false;
	RE::TESWorldSpace* currentCellWorldspace = nullptr;
	RE::TESWorldSpace* cachedWorldspace = nullptr;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::string cachedWorldspaceEditorID;
#endif
	bool worldspaceCacheValid = false;
	bool worldspaceDisabled = false;
	bool active = false;
	float sunAngle = 90.0f;
	float currentSkyRotation = D3D11_FLOAT32_MAX;
	RE::NiPointer<RE::BSMultiBoundNode> adjustedSkyRoot;
	RE::NiMatrix3 originalSkyRotation;
	RE::NiMatrix3 appliedSkyRotation;
	float altitude = 0.0f;
	float lastGameHour = -1.0f;
	float lastHoursPassed = -1.0f;
	uint64_t lastWorldLoadFrame = 0;
	uint64_t celestialTransitionGeneration = 0;
	float currentDim = 1.0f;
	float moonlightFade = 0.0f;
	float twilightCap = 0.0f;
	float moonNightWeight = 0.0f;
	float lightNightWeight = 0.0f;
	float volumetricNightWeight = 0.0f;
	float sunlightDimmingFactor = 1.0f;
	float volumetricLightingIntensityFactor = 1.0f;
	bool directionalFlashActive = false;
	bool sunBelowHorizon = false;
	WeatherColorAdjustment<RE::NiColor> sunlightAdjustment;
	WeatherColorAdjustment<RE::NiColor> moonGlareAdjustment;
	std::optional<std::array<float, 12>> originalVolumetric;
	std::array<float, 12> appliedVolumetric{};
	ClimateTimings timings{};
	RE::NiPoint3 rawDirections[BodyCount]{};
	RE::NiPoint3 directions[BodyCount]{};
	float intensities[BodyCount]{};
	std::array<RE::Moon::Phases::Phase, 2> moonPhases{ RE::Moon::Phases::Phase::kFull, RE::Moon::Phases::Phase::kFull };
	std::array<bool, 2> moonPhaseKnown{};
	std::unordered_map<RE::TESWeather*, RE::BGSLensFlare*> suppressedWeatherLensFlares;
	ShadowFader shadowFader;
	mutable std::mutex lightingStateMutex;
	LightingState publishedLighting;
	void PublishLightingState();
	struct SunCrossing
	{
		std::array<float, 6> key{};
		float hour = 0.0f;
		RE::NiPoint3 direction{};
		bool valid = false;
	};
	mutable std::array<SunCrossing, 3> sunCrossings{};

	void DisableOnConflict(std::string_view conflictName);
	void DrawWorldspaceSettings();
	void UpdateWorldspace();
	static RE::TESWorldSpace* GetCurrentWorldspace();
	void ResetRuntimeState();
	void RestoreWeatherColors(RE::Sky* sky);
	void RestoreSkyRotation();
	void ApplyWeatherLensFlareSetting(const RE::Sky* sky);
	void RestoreWeatherLensFlares();
	void Update(const RE::Sky* sky);
	float UpdateFadeClock(float hour);
	void SetSunAngle();
	void SetSkyRotation(const RE::Sky* sky, RE::TESObjectCELL* cell);
	float GetHeightAboveHorizon(const RE::NiPoint3& dir) const;
	float GetHorizonDim(float heightAboveHorizon) const;
	float GetMoonlightFadeProgress(float hours) const { return settings.HorizonFadeHours > 0.0f ? hours / settings.HorizonFadeHours : 1.0f; }
	void UpdateMoonlightFade(float advanceHours, bool immediate);
	float GetTwilightCap(float hour, float sunHeight) const;
	const SunCrossing& GetSunCrossing(float elevation, bool rising) const;
	void HoldLowSunDirection(float hour, const RE::NiPoint3& sunDir, RE::NiPoint3& shadowDir) const;
	RE::NiPoint3 GetSunDirectionAtHour(float hour) const;
	static float WrapHour(float hour);
	static RE::NiPoint3 CalculateVanillaSunDirection(float hour, float sunrise, float sunset);
	static float GetAlternateSunPhase(float hour, float sunrise, float sunset);
	static RE::NiPoint3 CalculateAlternateSunDirection(float hour, float sunrise, float sunset, float sunAngle);
	static RE::NiPoint3 GetApparentDirection(const RE::NiPoint3& dir, float altitude);
	void ProcessSun(const RE::Sky* sky, const RE::NiPoint3& dir, float height);
	void ProcessMoon(const RE::Moon* moon, Caster type);
	static void FadeSunAtHorizon(const RE::Sky* sky, float sunHeight);
	static void SetSunPosition(const RE::Sun* sun, const RE::NiPoint3& dir, float distance);
	static void SetMoonDirection(const RE::Moon* moon, const RE::NiPoint3& dir);
	static float GetDirectionalFlash(const RE::Sky* sky);
	static RE::BSVolumetricLightingRenderData GetDefaultVolumetricLighting();
	static RE::BSVolumetricLightingRenderData BlendNightVolumetricLighting(const RE::Sky* sky, float currentWeight, float lastWeight);
};
