#pragma once

#include "Buffer.h"
#include "Feature.h"
#include "SnowCover/Config.h"
#include "SnowCover/SourceColorPolicy.h"
#include "State.h"
#include "Utils/Game.h"
#include "Utils/HeightMap.h"
#include <array>
#include <atomic>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// C4324: the 16-byte-aligned PerFrame member requires padding in SnowCover.
#pragma warning(push)
#pragma warning(disable: 4324)

struct SnowCover : Feature
{
private:
	static constexpr float DEFAULT_FOLIAGE_EFFECT_OFFSET = -2048.0f;
	static constexpr float DEFAULT_UV_SCALE = 0.5f;
	static constexpr float DEFAULT_PEAK_MAIN_ANGLE = 0.45f;
	static constexpr float DEFAULT_PEAK_ALT_ANGLE = 0.9f;
	static constexpr float DEFAULT_MIN_ANGLE = 0.3f;
	static constexpr float DEFAULT_MAX_ANGLE = 0.9f;
	static constexpr float DEFAULT_MAIN_SPEC = 0.02f;
	static constexpr float DEFAULT_ALT_SPEC = 0.02f;
	static constexpr float DEFAULT_MAP_ZSCALE = 75000.0f;
	static constexpr float DEFAULT_GLINT_1 = 1.2f;
	static constexpr float DEFAULT_GLINT_2 = 33.f;
	static constexpr float DEFAULT_GLINT_3 = .15f;
	static constexpr float DEFAULT_GLINT_4 = 2.f;
	static constexpr float DEFAULT_BLEND_SMOOTHNESS = 5000.0f;
	static constexpr float DEFAULT_WEATHER_FADE_START = 60000.0f;
	static constexpr float DEFAULT_WEATHER_FADE_END = 150000.0f;
	static constexpr float DEFAULT_OBJECT_FADE_START = 6144.0f;
	static constexpr float DEFAULT_OBJECT_FADE_END = 9192.0f;
	static constexpr float DEFAULT_OBJECT_FADE_AMOUNT = 0.0f;
	static constexpr float2 DEFAULT_MAP_MIN = float2(-233472.0, 208896.0);
	static constexpr float2 DEFAULT_MAP_MAX = float2(253952.0, -176128.0);
	static constexpr float DEFAULT_SUMMER_HEIGHT_OFFSET = 20000.0f;
	static constexpr float DEFAULT_WINTER_HEIGHT_OFFSET = -20000.0f;
	static constexpr uint DEFAULT_PEAK_SUMMER_MONTH = 6;
	static constexpr uint DEFAULT_PEAK_WINTER_MONTH = 0;
	static constexpr uint32_t FIRST_SRV_SLOT = 112;
	static constexpr uint32_t MAX_FIRE_MELT_SOURCES = 8;
	static constexpr uint32_t MAX_TRACKED_FIRES = 64;
	static constexpr uint32_t MAX_FIRE_BASE_CLASSIFICATIONS_PER_SCAN = 512;
	static constexpr float FIRE_MELT_MAX_DISTANCE = 16384.0f;
	static constexpr float FIRE_MELT_DISTANCE_FADE = 2048.0f;
	static constexpr float FIRE_MELT_SLOT_FADE = 512.0f;
	static constexpr float FIRE_MELT_MIN_RADIUS = 16.0f;
	static constexpr float FIRE_MELT_MAX_RADIUS = 512.0f;
	static constexpr float FIRE_MELT_CLUSTER_DISTANCE = 256.0f;
	static constexpr float FIRE_MELT_MAX_REF_OFFSET = 4096.0f;
	static constexpr float FIRE_MELT_SCAN_INTERVAL = 0.25f;
	static constexpr uint32_t FIRE_MELT_GRACE_SCANS = 3;
	static constexpr float FIRE_MELT_FADE_TIME = 1.0f;
	static constexpr uint32_t FIRE_MELT_FOOTPRINT_SAMPLES = 32;
	static constexpr float FIRE_MELT_FOOTPRINT_SMOOTHING = 0.5f;
	static constexpr float DEFAULT_ROOFTOP_SNOW = 3000.0f;
	static constexpr float DEFAULT_ROOFTOP_HEIGHT = 192.0f;
	static constexpr float DEFAULT_ROOFTOP_EXPOSURE = 0.7f;

public:
	std::string GetName() override { return "Snow Cover"; }
	std::string GetShortName() override { return "SnowCover"; }
	std::string_view GetCategory() const override { return FeatureCategories::kSky; }
	std::string_view GetShaderDefineName() override { return "SNOW_COVER"; }

	bool HasShaderDefine(RE::BSShader::Type type) override
	{
		return type == RE::BSShader::Type::Lighting || type == RE::BSShader::Type::Grass || type == RE::BSShader::Type::DistantTree;
	}
	std::string GetDisplayName() override { return "Snow Cover"; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Adds seasonal snow, changing plant colors and optional melting around fires.", {} };
	}

	struct UserSettings
	{
		uint EnableExpensiveFoliage = 0;
		float SnowHeightOffset = 0.0f;
		uint AffectHavok = 0;
		uint AffectFloraTint = 0;

		float RooftopSnow = DEFAULT_ROOFTOP_SNOW;
		float RooftopHeight = DEFAULT_ROOFTOP_HEIGHT;
		float RooftopExposure = DEFAULT_ROOFTOP_EXPOSURE;
		uint Enable = 0;

		uint EnableGlints = 0;
		uint EnableRooftops = 0;
		uint EnableFoliageTint = 0;
		uint EnableBoundsCulling = 1;
	};
	static_assert(sizeof(UserSettings) == 48);

	struct WorldSettings
	{
		uint EnableSnowCover = false;
		uint AffectGrassTint = true;
		uint AffectTreeTint = true;
		float FoliageHeightOffset = DEFAULT_FOLIAGE_EFFECT_OFFSET;

		float UVScale = DEFAULT_UV_SCALE;
		float PeakMainAngle = DEFAULT_PEAK_MAIN_ANGLE;
		float PeakAltAngle = DEFAULT_PEAK_ALT_ANGLE;
		float MinAngle = DEFAULT_MIN_ANGLE;

		float MaxAngle = DEFAULT_MAX_ANGLE;
		float MainSpec = DEFAULT_MAIN_SPEC;
		float AltSpec = DEFAULT_ALT_SPEC;
		float mapZscale = DEFAULT_MAP_ZSCALE;

		float2 mapScale;
		float2 mapOffset;
		float ScreenSpaceScale = DEFAULT_GLINT_1;
		float LogMicrofacetDensity = DEFAULT_GLINT_2;
		float MicrofacetRoughness = DEFAULT_GLINT_3;
		float DensityRandomization = DEFAULT_GLINT_4;

		float4 MainTint = float4(1.0f, 1.0f, 1.0f, 1.0f);
		float4 AltTint = float4(1.0f, 1.0f, 1.0f, 1.0f);

		float BlendSmoothness = DEFAULT_BLEND_SMOOTHNESS;
		float WeatherFadeStart = DEFAULT_WEATHER_FADE_START;
		float WeatherFadeEnd = DEFAULT_WEATHER_FADE_END;
		float ObjectFadeStart = DEFAULT_OBJECT_FADE_START;

		float ObjectFadeEnd = DEFAULT_OBJECT_FADE_END;
		float ObjectFadeAmount = DEFAULT_OBJECT_FADE_AMOUNT;
		uint LandscapeSnowColorMask = 0;
		uint SnowfallOnly = 0;
	};
	static_assert(sizeof(WorldSettings) % 16 == 0);
	static_assert(sizeof(WorldSettings) == 144);
	static_assert(offsetof(WorldSettings, LandscapeSnowColorMask) == 136);
	static_assert(offsetof(WorldSettings, SnowfallOnly) == 140);

	struct FireMeltData
	{
		uint Count = 0;
		float Strength = 0.0f;
		float RadiusScale = 1.0f;
		uint pad = 0;
		float4 Spheres[MAX_FIRE_MELT_SOURCES]{};
	};
	static_assert(sizeof(FireMeltData) == 16 + 16 * MAX_FIRE_MELT_SOURCES);

	struct alignas(16) PerFrame
	{
		float Month;
		float TimeSnowing;
		float SnowingDensity;
		float SeasonalAltitude;

		UserSettings settings;
		WorldSettings wsettings;
		FireMeltData fireMelt;
	};
	static_assert(sizeof(PerFrame) % 16 == 0);
	static_assert(sizeof(PerFrame) == 208 + sizeof(FireMeltData));
	static_assert(offsetof(PerFrame, settings) == 16);
	static_assert(offsetof(PerFrame, wsettings) == 64);
	static_assert(offsetof(PerFrame, fireMelt) == 208);

	struct FireMeltSettings
	{
		bool Enabled = false;
		float RadiusScale = 4.0f;
		float Strength = 1.0f;
	};

	UserSettings settings;
	WorldSettings wsettings;
	FireMeltSettings fireMeltSettings;
	bool meltWetnessEnabled = false;
	PerFrame perFrame{};

	struct TrackedFire
	{
		RE::FormID refID = 0;
		uint32_t cluster = 0;
		RE::NiPoint3 sampleCenter;
		float sampleRadius = 0.0f;
		RE::NiPoint3 center;
		float radius = 0.0f;
		float strength = 0.0f;
		uint32_t missedScans = 0;
		uint32_t samples = 0;
	};

	struct FireCluster
	{
		RE::FormID refID = 0;
		uint32_t cluster = 0;
		RE::NiBound bound;
		float distanceSq = 0.0f;
	};

	std::vector<TrackedFire> trackedFires;
	std::vector<RE::NiBound> fireSamples;
	std::vector<FireCluster> fireClusters;
	std::vector<std::pair<float, uint32_t>> fireOrder;
	std::unordered_map<RE::FormID, bool> fireBaseCache;
	float fireScanTimer = FIRE_MELT_SCAN_INTERVAL;
	bool fireMeltSnap = true;

	void UpdateFireMelt();
	bool ScanFireSources();
	void UploadFireMelt();

	PerFrame GetCommonBufferData(bool inWorld);

	std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 7> views;

	std::string status;
	std::string lastWorldspace;
	std::filesystem::path mapTexture;
	std::filesystem::path mainTexture;
	std::filesystem::path alternateTexture;
	bool useLandscapeSnowColor = true;
	/** Match loaded legacy sources after the caller checks matching is active. Render thread only. */
	bool MatchesLegacySnowSource(const RE::BSFixedString& normalizedPath) const;
	// Even an empty BSFixedString releases through the engine on destruction.
	std::optional<std::array<RE::BSFixedString, 2>> landscapeSnowColorKeys;
	std::array<std::string, 2> landscapeSnowColorPaths{};

	float snowingSpeed = 1.0f;
	float meltingSpeed = 1.0f;
	float2 mapMin = DEFAULT_MAP_MIN;
	float2 mapMax = DEFAULT_MAP_MAX;
	uint MaxSummerMonth = DEFAULT_PEAK_SUMMER_MONTH;
	uint MaxWinterMonth = DEFAULT_PEAK_WINTER_MONTH;
	float SummerHeightOffset = DEFAULT_SUMMER_HEIGHT_OFFSET;
	float WinterHeightOffset = DEFAULT_WINTER_HEIGHT_OFFSET;

	double lastGameHours = -1.0;
	Util::FrameChecker frame;
	Util::FrameChecker fireFrame;
	float timeSnowing = 0.0f;
	float snowingDensity = 0.0f;
	std::vector<std::string> geometryNames;
	std::unordered_set<std::string_view> whitelist;
	std::unordered_set<std::string_view> blacklist;

	void SetupResources() override;
	/** @brief Applies the master switch without recompiling shaders. */
	void Reset() override;
	/** Resets timeline state on an actual save load, preserving it through travel loading screens. */
	void ResetRuntimeStateAfterGameLoad();
	void Prepass() override;
	/** @brief Binds snow textures for cubemap materials. */
	void ReflectionsPrepass() override { Prepass(); }
	/** @brief Adds an optional snow condition to Survival Mode's region spell. */
	void DataLoaded() override;

	void DrawSettings() override;

	void LoadSettings(json& o_json) override;
	void SaveSettings(json& o_json) override;
	void ValidateSettingsForSave(const json& values) const override;
	void OnSettingsSaved() override;
	std::string_view GetSettingsFooterText() const override { return "Save includes global settings and every edited region. Installed region files are kept unchanged."; }

	void RestoreDefaultSettings() override;
	void Reload();
	/** Saves all personal snow settings through the ordinary CSX save transaction. */
	bool SaveConfig();
	/** Current in-memory world controls, including texture paths. */
	json GetWorldConfig() const;
	void ResetWorldConfig();
	void UpdateMapTransform();

	/** Applies snow flags within the existing draw route and restores them deterministically. */
	template <class Draw>
	void RenderPass(const RE::BSRenderPass* pass, Draw&& draw)
	{
		const uint32_t previous = BeginPass(pass);
		const SKSE::stl::scope_exit restore([&] { EndPass(previous); });
		draw();
	}
	bool IsActive() const { return loaded && active.load(std::memory_order_relaxed) && texturesLoaded && wsettings.EnableSnowCover; }
	std::string_view GetShaderCacheAbiVersion() override { return "7"; }
	bool SupportsPerformanceCostMeasurement() const override { return true; }
	bool IsPerformanceCostMeasurementEnabled() const override { return settings.Enable != 0; }
	void SetPerformanceCostMeasurementEnabled(bool value) override { settings.Enable = value; }
	bool HasPerformanceSettings() const override { return true; }
	void DrawPerformanceSettings(bool advanced) override;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Inspects snow state or applies validated session settings and world configuration. */
	json Control(const json& args);
	json GetDiagnostics();
	/** Schemas also drive strict DevBench input validation. */
	static json GetControlSchemas();
#endif

private:
	std::atomic<bool> active{ false };
	bool resourcesReady = false;
	bool wasLoading = false;
	std::atomic<bool> reloadRequested{ false };
	std::atomic<bool> refreshTextures{ false };
	uint32_t BeginPass(const RE::BSRenderPass* pass);
	void EndPass(uint32_t previous);
	void PublishSurvival(bool snowy);
	std::atomic<bool> survivalRequested{ false };
	bool texturesLoaded = false;
	void ResetRuntimeState(bool preserveSnow = false);
	SnowConfig::Overrides worldOverrides;
	json worldConfigBase = json::object();
	json appliedWorldConfig = json::object();
	bool editGlobal = true;
	bool editingTexture = false;
	bool worldEditsPending = false;
	std::string worldEditError;
	/** Applies validated personal edits to the current installed region configuration. */
	void ApplyWorldOverrides();
	/** Regional edits require the displayed configuration to match the current world. */
	bool HasCurrentWorldConfig() const;
	/** Previews changed drafts once editing finishes, retaining invalid drafts for correction. */
	void ApplyPendingWorldEdits();
	void UpdateFrame();
	void LoadGeometryLists();
	bool LoadWorldConfig(const json& config, bool worldTransition = false);
	bool LoadTextures();
	bool TryLoadTextures();
	void ValidateSettings();
	void DrawCoverageSettings();
	void DrawWorldActions();
	void DrawSeasonSettings(json& config);
	void DrawWorldSettings(json& config);
	void DrawMaterialSettings(json& config);
	bool IsBuilding(RE::TESObjectREFR* ref);
	bool IsSnowFree(const RE::BSRenderPass* pass, uint32_t flags) const;
	void UpdateSurvival();
	void ReleaseTextures();
	Util::HeightMap snowMap;
	std::unordered_map<RE::FormID, bool> buildingBaseCache;
	bool survivalEnabled = false;
	std::atomic<bool> survivalSnowy{ false };
	float survivalSnowAmount = 0.0f;
	RE::TESGlobal* survivalGlobal = nullptr;
};

#pragma warning(pop)
