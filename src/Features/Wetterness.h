#pragma once

#include "Buffer.h"
#include <atomic>
#include <cstddef>

struct Wetterness : Feature
{
private:
	static constexpr std::string_view MOD_ID = "112739";

public:
	virtual inline std::string GetName() override { return "Wetterness"; }
	virtual inline std::string GetShortName() override { return "Wetterness"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "WETTERNESS"; }
	std::string_view GetShaderCacheAbiVersion() override { return "7"; }
	virtual std::string_view GetCategory() const override { return "Water"; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Adds rain and snowmelt wetness, puddles, shore wetness and raindrop effects.",
			{ "Dynamic surface wetness based on weather conditions",
				"Realistic puddle formation and shore wetness effects",
				"Animated raindrop effects with splashes and ripples",
				"Configurable wetness intensity and weather transitions",
				"Support for skin wetness and configurable wet reflection response" }
		};
	}

	bool HasShaderDefine(RE::BSShader::Type type) override
	{
		return type == RE::BSShader::Type::Lighting ||
		       type == RE::BSShader::Type::Water ||
		       type == RE::BSShader::Type::Grass;
	};

	struct Settings
	{
		uint EnableWetterness = true;
		float MaxRainWetness = 1.5f;
		float MaxPuddleWetness = 2.5f;
		float MaxShoreWetness = 0.75f;
		uint ShoreRange = 38;
		// User/persisted value in game units.
		float PuddleRadiusWorldUnits = 119.05f;
		float PuddleMaxAngle = 0.75f;
		float PuddleMinWetness = 0.525f;
		float MinRainWetness = 0.60f;
		float SkinWetness = 1.0f;
		float WeatherTransitionSpeed = 3.0f;
		// Surface drying-time controls in hours (1..24).
		float StoneDryingMultiplier = 6.0f;
		float DirtDryingMultiplier = 12.0f;
		float GrassDryingMultiplier = 3.0f;

		// Raindrop fx settings
		uint EnableRaindropFx = true;
		uint EnableSplashes = true;
		uint EnableRipples = true;
		uint EnableModernWetReflection = true;
		uint EnableLegacyWetReflection = false;
		// Derived runtime shader scale (from modern/legacy UI reflection sliders), not a persisted UI control.
		float WetIndirectSpecularScale = 0.8f;
		// User/persisted value in game units.
		float RaindropFxRangeWorldUnits = 2000.0f;
		float RaindropGridSize = 3.f;
		float RaindropInterval = 0.5f;
		float RaindropChance = 0.8f;
		float SplashesLifetime = 6.0f;
		float SplashesStrength = 1.2f;
		float SplashesMinRadius = .35f;
		float SplashesMaxRadius = .5f;
		float RippleStrength = 2.0f;
		float RippleRadius = .6f;
		float RippleBreadth = .40f;
		float RippleLifetime = .30f;

		// Wetness tuning controls.
		float PostRainPuddleWaterStrength = 2.5f;
		float RaindropTransitionFalloff = 2.0f;
		float WetDarkeningStrength = 0.85f;
		float WetHighlightReduction = 2.5f;
		uint EnableForwardReflectionBias = true;
		uint EnableVanillaReflectionCompensation = true;
		float WetFilmSpecularFloorScale = 2.0f;
		float RainContactWetnessScale = 1.75f;
	};
	static_assert(sizeof(Settings) == 160, "Wetterness::Settings layout changed; update wetness shader/CB contract.");
	static_assert(offsetof(Settings, WeatherTransitionSpeed) == 40, "Wetterness::Settings WeatherTransitionSpeed offset changed.");
	static_assert(offsetof(Settings, EnableRaindropFx) == 56, "Wetterness::Settings EnableRaindropFx offset changed.");
	static_assert(offsetof(Settings, WetIndirectSpecularScale) == 76, "Wetterness::Settings WetIndirectSpecularScale offset changed.");
	static_assert(offsetof(Settings, RaindropGridSize) == 84, "Wetterness::Settings RaindropGridSize offset changed.");
	static_assert(offsetof(Settings, RippleLifetime) == 124, "Wetterness::Settings RippleLifetime offset changed.");
	static_assert(offsetof(Settings, WetHighlightReduction) == 140, "Wetterness::Settings WetHighlightReduction offset changed.");
	static_assert(offsetof(Settings, EnableForwardReflectionBias) == 144, "Wetterness::Settings EnableForwardReflectionBias offset changed.");
	static_assert(offsetof(Settings, EnableVanillaReflectionCompensation) == 148, "Wetterness::Settings EnableVanillaReflectionCompensation offset changed.");
	static_assert(offsetof(Settings, WetFilmSpecularFloorScale) == 152, "Wetterness::Settings WetFilmSpecularFloorScale offset changed.");
	static_assert(offsetof(Settings, RainContactWetnessScale) == 156, "Wetterness::Settings RainContactWetnessScale offset changed.");

	// Shader-facing wetness settings layout.
	// Only the shader-consumed core settings live here; extra wetness controls are packed into the explicit tail lanes below.
	struct ShaderSettings
	{
		uint EnableWetterness = true;
		float MaxRainWetness = 1.5f;
		float MaxPuddleWetness = 2.5f;
		float MaxShoreWetness = 0.75f;
		uint ShoreRange = 38;
		// Shader/runtime value in game units.
		float PuddleRadius = 119.05f;
		float PuddleMaxAngle = 0.75f;
		float PuddleMinWetness = 0.525f;
		float MinRainWetness = 0.60f;
		float SkinWetness = 1.0f;
		float PuddleLayout = 3.0f;
		float StoneDryingMultiplier = 6.0f;
		float DirtDryingMultiplier = 12.0f;
		float GrassDryingMultiplier = 3.0f;

		uint EnableRaindropFx = true;
		uint EnableSplashes = true;
		uint EnableRipples = true;
		uint EnableModernWetReflection = true;
		uint EnableLegacyWetReflection = false;
		float WetIndirectSpecularScale = 0.8f;
		// Shader/runtime value in game units.
		float RaindropFxRange = 2000.0f;
		float RaindropGridSize = 3.f;
		float RaindropInterval = 0.5f;
		float RaindropChance = 0.8f;
		float SplashesLifetime = 6.0f;
		float SplashesStrength = 1.2f;
		float SplashesMinRadius = .35f;
		float SplashesMaxRadius = .5f;
		float RippleStrength = 2.0f;
		float RippleRadius = .6f;
		float RippleBreadth = .40f;
		float RippleLifetime = .30f;

		float PostRainPuddleWaterStrength = 2.5f;
		float RaindropTransitionFalloff = 2.0f;
		float WetDarkeningStrength = 0.85f;
		float WetHighlightReduction = 2.5f;
		uint EnableForwardReflectionBias = true;
		uint EnableVanillaReflectionCompensation = true;
		float WetFilmSpecularFloorScale = 2.0f;
		float ShorePersistentDarkeningStrength = 0.0f;
	};
	static_assert(sizeof(ShaderSettings) == 160, "Wetterness::ShaderSettings layout changed; update wetness shader/CB contract.");
	static_assert(offsetof(ShaderSettings, PuddleLayout) == offsetof(Settings, WeatherTransitionSpeed),
		"Wetterness::ShaderSettings::PuddleLayout must match Settings::WeatherTransitionSpeed offset.");
	static_assert(offsetof(ShaderSettings, EnableRaindropFx) == offsetof(Settings, EnableRaindropFx),
		"Wetterness::ShaderSettings toggle offsets must match Settings.");
	static_assert(offsetof(ShaderSettings, WetIndirectSpecularScale) == offsetof(Settings, WetIndirectSpecularScale),
		"Wetterness::ShaderSettings reflection offsets must match Settings.");
	static_assert(offsetof(ShaderSettings, EnableForwardReflectionBias) == offsetof(Settings, EnableForwardReflectionBias),
		"Wetterness::ShaderSettings forward reflection bias offsets must match Settings.");
	static_assert(offsetof(ShaderSettings, EnableVanillaReflectionCompensation) == offsetof(Settings, EnableVanillaReflectionCompensation),
		"Wetterness::ShaderSettings vanilla reflection compensation offsets must match Settings.");
	static_assert(offsetof(ShaderSettings, WetFilmSpecularFloorScale) == offsetof(Settings, WetFilmSpecularFloorScale),
		"Wetterness::ShaderSettings wet-film specular floor offset must match Settings.");
	static_assert(offsetof(ShaderSettings, ShorePersistentDarkeningStrength) == 156,
		"Wetterness::ShaderSettings shore darkening offset changed.");

	struct PerFrame
	{
		REX::W32::XMFLOAT4X4 OcclusionViewProj;
		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;
		ShaderSettings settings;
		// Packed wetness control lanes matching SharedData.hlsli after ShorePersistentDarkeningStrength.
		uint PackedPostRainControl = 0;
		uint PackedRainReflectionControl = 0;
		uint WetnessDistanceFadeRangePacked = 0;
		float RainContactWetnessScale = 1.75f;
		float GrassWetnessPhase = 0.0f;
		float NightFactor = 0.0f;
		float GrassWetDarkeningStrength = 0.0f;
		uint PuddleMaskMode = 0;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);
	static_assert(offsetof(PerFrame, settings) == 80, "Wetterness::PerFrame settings offset changed.");
	static_assert(offsetof(PerFrame, PackedPostRainControl) == 240, "Wetterness::PerFrame tail-control offset changed.");
	static_assert(offsetof(PerFrame, GrassWetnessPhase) == 256, "Wetterness::PerFrame grass controls offset changed.");
	static_assert(offsetof(PerFrame, NightFactor) == 260, "Wetterness::PerFrame night factor offset changed.");
	static_assert(offsetof(PerFrame, GrassWetDarkeningStrength) == 264, "Wetterness::PerFrame grass darkening offset changed.");
	static_assert(offsetof(PerFrame, PuddleMaskMode) == 268, "Wetterness::PerFrame puddle mask mode offset changed.");
	static_assert(sizeof(PerFrame) == 272, "Wetterness::PerFrame size changed; update wetness shader/CB contract.");
	static_assert((sizeof(PerFrame) % 16) == 0, "Wetterness::PerFrame must stay 16-byte sized");

	struct DebugSettings
	{
		bool EnableWetnessOverride = false;
		bool EnablePuddleOverride = false;
		bool EnableRainOverride = false;
		bool EnableIntExOverride = false;
		float2 WetnessOverride = float2(0.0f, 0.0f);
		float2 PuddleWetnessOverride = float2(0.0f, 0.0f);
		float2 RainOverride = float2(0.0f, 0.0f);
	} debugSettings;

	/** Selects the puddle-footprint generation path used by lighting shaders. */
	enum class PuddleMaskMode : uint32_t
	{
		Simple = 0,
		Textured = 1,
		TexturedHighQuality = 2,
		LegacyProcedural = 3
	};

	Settings settings;
	std::atomic<bool> enableVanillaRipples{ false };
	/** Updates the CPU-only native ripple policy without changing the shader buffer layout. */
	void SetVanillaRipplesEnabled(bool enabled);
	PuddleMaskMode puddleMaskMode = PuddleMaskMode::Textured;
	bool restrictPuddleSlopes = true;
	bool preserveWetnessHighlights = true;
	bool enableWeatherDrivenDryingModel = true;
	float puddleDryingHours = 15.0f;
	float puddleLayout = 3.0f;
	float modernWetIndirectSpecularScale = 0.75f;
	float legacyWetIndirectSpecularScale = 0.50f;
	float rainReflectionBalance = 0.5f;
	float puddleSkyReflectionScale = 0.5f;
	float postRainWaterClarity = 0.75f;
	float shorePersistentDarkeningStrength = 1.1f;
	float wetnessDistanceFadeRange = 10000.0f;
	static constexpr float kDefaultRainGrassGlossiness = 60.0f;
	static constexpr float kDefaultRainGrassSpecularStrength = 1.0f;
	static constexpr float kDefaultRainGrassDarkening = 0.15f;
	static constexpr float kMinRainGrassDarkening = 0.0f;
	static constexpr float kMaxRainGrassDarkening = 0.5f;
	float rainGrassGlossiness = kDefaultRainGrassGlossiness;
	float rainGrassSpecularStrength = kDefaultRainGrassSpecularStrength;
	float rainGrassDarkening = kDefaultRainGrassDarkening;
	// Climate preset system
	enum class ClimatePreset : uint32_t
	{
		Custom = 0,
		Legacy = 1,
		NordicStandard = 2,
		ArcticTundra = 3,
		TemperateCoastal = 4,
		MonsoonExtreme = 5
	};
	struct ClimateSettings
	{
		float wetnessMultiplier;
		float puddleMultiplier;
		float transitionSpeed;
		float raindropChance;
		float raindropGridSize;
		float raindropInterval;
	};
	static constexpr ClimatePreset defaultPreset = ClimatePreset::NordicStandard;
	ClimatePreset climatePreset = defaultPreset;

	PerFrame GetCommonBufferData() const;
	void PostPostLoad() override;
	/** Maps the persisted ground-film scale to the user-facing percentage. */
	float GetRainFilmPercent() const;
	/** Updates rain-film strength without resetting accumulation; nonfinite input retains the current value. */
	void SetRainFilmPercent(float percent);
	float GetEffectiveGrassGlossiness(float dryGlossiness, const PerFrame& frameData) const;
	float GetEffectiveGrassSpecularStrength(float drySpecularStrength, const PerFrame& frameData) const;

	/** Creates the cached puddle mask, falling back to Simple on failure. */
	virtual void SetupResources() override;
	virtual void Prepass() override;

	std::vector<std::string> GetPerformancePresetNames() const override;
	std::string GetPerformancePresetName() const override;
	bool ApplyPerformancePreset(std::string_view a_name) override;
	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return settings.EnableWetterness != 0; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Uses the native runtime control without replacing the current tuning. */
	void SetPerformanceToggleEnabled(bool a_enabled) override;
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void RestoreDefaultSettings() override;

	virtual bool SupportsVR() override { return true; };
	virtual bool IsCore() const override { return false; };
	bool IsRuntimeActive() const { return loaded && settings.EnableWetterness != 0; }
	bool IsRuntimeProcessingActive() const;
	/** Material drying hours (stone, grass, dirt, puddles) for a bounded precipitation load. */
	float4 GetDryingHours(float precipitationWeight) const;
	void ResetRuntimeStateAfterGameLoad() const { ResetRuntimeState(); }

	// Override to provide weather analysis configuration
	virtual WeatherAnalysisConfig GetWeatherAnalysisConfig() const override
	{
		return WeatherAnalysisConfig("Rain & Wetterness Analysis", [this]() {
			this->DrawWeatherAnalysis();
		});
	}

	// Constants and utilities for rain intensity calculations
	static constexpr float MAX_RAIN_PARTICLE_DENSITY = 3.0f;

	float CalculatePrecipitationRate(float raindropChance, float raindropGridSizeGameUnits, float raindropIntervalSeconds, float mlPerDrop = 0.01f) const;
	static const ClimateSettings& GetClimateSettings(ClimatePreset preset);
	void ApplyClimatePreset(ClimatePreset preset);
	bool DoesCurrentSettingsMatchPreset(ClimatePreset preset) const;
	void DetectCurrentPreset();

private:
	void DrawEnabledCheckbox();
	void DrawVanillaRippleSettings();
	/** Draws the shared puddle-mask quality selector. */
	void DrawPuddleMaskSettings();
	void DrawWeatherAnalysis() const;
	void ResetRuntimeState() const;
	bool HasPendingDrying() const;
	void DecayRainHistory(float deltaSeconds) const;
	float UpdateRuntimeClock(bool gamePaused) const;
	PerFrame MakeDryPerFrameData() const;
	void ApplyReflectionSettings(ShaderSettings& a_settings) const;
	void InvalidateSanitizedSettingsCache();
	const Settings& GetSanitizedSettings() const;

	struct RuntimeState
	{
		float wetnessDepth = 0.0f;
		float puddleDepth = 0.0f;
		float rainEventExposure = 0.0f;
		float rainEventWeight = 0.0f;
		float postRainEventWeight = 0.0f;
		float postRainElapsedSeconds = 0.0f;
		float postRainStartWetnessDepth = 0.0f;
		float postRainStartPuddleDepth = 0.0f;
		float grassLightingWetnessPhase = 0.0f;
		double rainTimerSeconds = 0.0;
		double lastGameTimeSeconds = 0.0;
		bool hasLastGameTime = false;
		bool wasRainingLastFrame = false;
	};
	mutable RuntimeState runtimeState{};
	mutable Settings sanitizedSettingsCache{};
	mutable bool sanitizedSettingsCacheValid = false;
	winrt::com_ptr<ID3D11ShaderResourceView> puddleMaskSrv;
	bool rainResourcesBound = false;
};
