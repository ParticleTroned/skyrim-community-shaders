#pragma once

#include "Utils/PointShadowCorrection.h"
#include "Utils/RuntimeToggle.h"

#include "Buffer.h"
#include "OverlayFeature.h"
#include "Utils/LazyShader.h"
#include "Utils/PointLightFlags.h"

#include "Features/LightLimitFix/EffectSpotlight.h"
#include "Features/LightLimitFix/LightAttach.h"
#include "Features/LightLimitFix/LightCountDiagnostics.h"
#include "Features/LightLimitFix/ParticleLightCache.h"
#include "Features/LightLimitFix/ParticleLightDetection.h"
#include "Features/LightLimitFix/ParticleLights.h"
#include "Features/LightLimitFix/PreparedPointLightColours.h"
#include "Features/LightLimitFix/SceneLightSnapshot.h"
#include "Features/LightLimitFix/ShadowCullingPolicy.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>
#include <unordered_map>

class ParticleLights;
struct LightLimitFix : OverlayFeature
{
private:
	Util::RuntimeToggle runtimeToggle{ false };
	PointShadowCorrection::RuntimeState pointShadowCorrection;
	void DrawPointShadowCorrectionSettings();
	void DrawLightCountDiagnostics();
	LightLimitFixDetail::LightCountDiagnostics lightCountDiagnostics;
	static constexpr std::string_view MOD_ID = "99548";
	eastl::hash_map<RE::BSLight*, RE::NiLight*> effectLightValidationCache;
	using SceneLightSnapshot = LightLimitFixDetail::SceneLightSnapshot<RE::NiPointer<RE::BSLight>>;
	std::unordered_map<RE::ShadowSceneNode*, SceneLightSnapshot> sceneLightSnapshots;
	bool sceneLightSnapshotFailed = false;
	/// Retain VR lights on the render thread until frame or load reset.
	const SceneLightSnapshot* GetSceneLightSnapshot(RE::ShadowSceneNode* a_node);
	/// Select live native VR shadow work and retain its owner through each render call.
	static void RenderVRShadowLights(RE::ShadowSceneNode* a_node, std::uint32_t& a_index);

public:
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Request one correlated CPU sample without enabling shader visualisation. */
	std::uint64_t RequestLightCountDiagnostics();
	/** Read the retained API result without starting or extending collection. */
	json GetLightCountDiagnostics() const;
#endif

	/** @brief Read or stage the preference without touching render-owned settings. */
	bool IsContactShadowsRequested() const { return runtimeToggle.Get(); }
	void SetContactShadowsEnabled(bool enabled) { runtimeToggle.Set(enabled); }

	using PointShadowMode = PointShadowCorrection::Mode;
	/** Stage only this preference; rendering publishes it at a safe frame boundary. */
	void SetPointShadowCorrection(PointShadowMode mode) { pointShadowCorrection.Request(mode); }
	PointShadowMode GetRequestedPointShadowCorrection() const { return pointShadowCorrection.Requested(); }
	PointShadowMode GetAppliedPointShadowCorrection() const { return pointShadowCorrection.Applied(); }
	/** Keep disabled shadow passes out of the feature-availability lookup. */
	PointShadowMode GetEffectivePointShadowCorrection() const
	{
		const auto mode = pointShadowCorrection.Applied();
		return mode != PointShadowMode::Off && IsPointShadowCorrectionAvailable() ? mode : PointShadowMode::Off;
	}
	bool IsPointShadowCorrectionPending() const { return pointShadowCorrection.Pending(); }
	bool IsPointShadowCorrectionAvailable() const;
	/** Runs even when LLF is unavailable, so saved preferences can settle independently. */
	void ApplyPointShadowCorrection();

	virtual inline std::string GetName() override { return "Light Limit Fix"; }
	virtual inline std::string GetShortName() override { return "LightLimitFix"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "LIGHT_LIMIT_FIX"; }
	std::string_view GetShaderCacheAbiVersion() override { return "effect-spotlights-v2+prepared-point-light-colours-v1"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Adds particle and placed lights, with controls for shadows, light updates, and heat distortion.",
			{ "Supported particle effects and placed light sources",
				"Contact shadows and native shadow-map culling",
				"Configurable light update frequency",
				"Heat distortion around lights",
				"Light counts and diagnostic views" }
		};
	}

	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	using LightFlags = PointLightFlags::Flags;

	struct PositionOpt
	{
		float3 data;
		uint pad0;
	};

	struct alignas(16) LightData
	{
		float3 color;
		float fade = 1.0f;
		float radius;
		float invRadius;
		float fadeZone;
		float sizeBias;
		PositionOpt positionWS[2];
		uint128_t roomFlags = uint32_t(0);
		stl::enumeration<LightFlags> lightFlags;
		uint32_t shadowMaskIndex = 0;
		uint32_t effectSpotlightIndex = 0;
		float effectSpotlightHalfFalloff = 0.0f;
	};
	STATIC_ASSERT_ALIGNAS_16(LightData);
	static_assert(sizeof(LightData) == 96);
	static_assert(offsetof(LightData, effectSpotlightIndex) == 88);
	static_assert(offsetof(LightData, effectSpotlightHalfFalloff) == 92);

	eastl::vector<LightData> lightScratch;

	struct ClusterAABB
	{
		float4 minPoint;
		float4 maxPoint;
	};

	struct alignas(16) LightGrid
	{
		uint offset;
		uint lightCount;
		uint pad0[2];
	};
	STATIC_ASSERT_ALIGNAS_16(LightGrid);

	struct alignas(16) LightBuildingCB
	{
		float LightsNear;
		float LightsFar;
		uint pad0[2];
		uint ClusterSize[4];
	};
	STATIC_ASSERT_ALIGNAS_16(LightBuildingCB);

	struct alignas(16) LightCullingCB
	{
		uint LightCount;
		uint ContactShadowFlags;
		uint ContactShadowParams;
		uint PreparePointLightColours;
		uint ClusterSize[4];
	};
	STATIC_ASSERT_ALIGNAS_16(LightCullingCB);
	static_assert(sizeof(LightCullingCB) == 32);

	struct alignas(16) PerFrame
	{
		uint EnableLightsVisualisation;
		uint LightsVisualisationMode;
		uint ContactShadowFlags;
		uint ContactShadowParams;
		uint ClusterSize[3];
		uint ClusteredLightFlags;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);
	static_assert(sizeof(PerFrame) == 32);
	static_assert(offsetof(PerFrame, ClusteredLightFlags) == 28);

	PerFrame GetCommonBufferData();

	struct alignas(16) StrictLightDataCB
	{
		uint NumStrictLights;
		int RoomIndex;
		uint ShadowBitMask;
		uint pad0;
		LightData StrictLights[15];
	};
	STATIC_ASSERT_ALIGNAS_16(StrictLightDataCB);
	static_assert(std::is_trivially_copyable_v<StrictLightDataCB>);
	static_assert(offsetof(StrictLightDataCB, StrictLights) == 16);
	static_assert(sizeof(StrictLightDataCB) == 1456);

	StrictLightDataCB strictLightDataTemp{};
	StrictLightDataCB uploadedStrictLightData{};
	bool strictLightUploadValid = false;
	bool strictLightUploadWorld = false;

	struct CachedParticleLight
	{
		float grey;
		RE::NiPoint3 position;
		float radius;
	};

	ConstantBuffer* strictLightDataCB = nullptr;

	int eyeCount = !REL::Module::IsVR() ? 1 : 2;
	bool previousEnableLightsVisualisation = false;
	bool currentEnableLightsVisualisation = false;

	Util::LazyShader<ID3D11ComputeShader> clusterBuildingCS;
	Util::LazyShader<ID3D11ComputeShader> clusterCullingCS;

	ConstantBuffer* lightBuildingCB = nullptr;
	ConstantBuffer* lightCullingCB = nullptr;

	eastl::unique_ptr<Buffer> lights = nullptr;
	eastl::unique_ptr<Buffer> clusters = nullptr;
	eastl::unique_ptr<Buffer> lightIndexList = nullptr;
	eastl::unique_ptr<Buffer> lightGrid = nullptr;
	eastl::unique_ptr<Buffer> contactShadowIndexCounter = nullptr;
	eastl::unique_ptr<Buffer> contactShadowIndexList = nullptr;
	eastl::unique_ptr<Buffer> contactShadowGrid = nullptr;

	struct PreparedPointLightColour
	{
		float4 nonPBR;
		float4 pbr;
	};
	static_assert(sizeof(PreparedPointLightColour) == 32);
	eastl::unique_ptr<Buffer> preparedPointLightColours;
	LightLimitFixDetail::PreparedPointLightColours preparedColourState;

	std::uint32_t lightCount = 0;
	bool clusteredLightsAvailable = false;
	float lightsNear = 1;
	float lightsFar = 16384;

	struct ParticleEmitterLight
	{
		RE::NiPointer<RE::NiParticleSystem> node;
		RE::NiPointer<RE::NiPSysData> particleData;
		RE::NiColorA color;
		float radiusMult = 1.0f;
		float saturationMult = 1.0f;
		std::uint64_t sequence = 0;
	};

	struct ResolvedBillboardLight
	{
		RE::NiPoint3 position;
		float radius = 0.0f;
		float3 color{};
		std::uint32_t flickerSeed = 0;
		bool flicker = false;
		float flickerSpeed = 1.0f;
		float flickerIntensity = 0.0f;
		float flickerMovement = 0.0f;
		std::uint64_t sequence = 0;
	};

	struct ParticleLightKey
	{
		RE::BSGeometry* geometry = nullptr;
		RE::BSShaderProperty* shaderProperty = nullptr;

		bool operator==(const ParticleLightKey&) const = default;
	};

	struct ParticleLightKeyHash
	{
		[[nodiscard]] std::size_t operator()(const ParticleLightKey& a_key) const noexcept
		{
			std::size_t hash = reinterpret_cast<std::size_t>(a_key.geometry) >> 4;
			const std::size_t shaderPropertyHash = reinterpret_cast<std::size_t>(a_key.shaderProperty) >> 4;
			hash ^= shaderPropertyHash + std::size_t{ 0x9E3779B9u } + (hash << 6) + (hash >> 2);
			return hash;
		}
	};

	struct ParticleLightCacheSignature
	{
		RE::BSShaderMaterial* material = nullptr;
		RE::BSGraphics::TriShape* rendererData = nullptr;
		const std::uint8_t* rawVertexData = nullptr;
		bool billboard = false;

		bool operator==(const ParticleLightCacheSignature&) const = default;
	};

	struct ParticleLightReference
	{
		bool valid = false;
		bool billboard = false;
		// True when baseColor should still be multiplied by the billboard effect material/emittance.
		bool applyEffectMaterialTint = true;
		ParticleLights::Config config{};
		bool hasGradientConfig = false;
		ParticleLights::GradientConfig gradientConfig{};
		RE::NiColorA baseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
		std::uint64_t configVersion = 0;
	};

	struct ParticleLightCacheEntry
	{
		ParticleLightReference reference{};
		ParticleLightCacheSignature signature{};
		RE::BSFixedString sourceTexturePath;
		RE::BSFixedString gradientTexturePath;
		std::uint32_t lastSeenFrame = 0;
		std::uint32_t tintResolvedFrame = 0;
	};

	struct ParticleLightDiagnostics
	{
		std::atomic<std::size_t> currentEmitters{ 0 };
		std::atomic<std::size_t> currentBillboards{ 0 };
		std::atomic<std::size_t> cacheEntries{ 0 };
	};

	LightLimitFixDetail::ParticleLightCache<ParticleLightKey, ParticleLightCacheEntry, ParticleLightKeyHash> particleLightsReferences;
	std::mutex particleLightsCacheMutex;

	eastl::vector<ParticleEmitterLight> queuedParticleEmitters;
	eastl::vector<ParticleEmitterLight> currentParticleEmitters;
	eastl::vector<ResolvedBillboardLight> queuedBillboardLights;
	eastl::vector<ResolvedBillboardLight> currentBillboardLights;
	eastl::hash_map<ParticleLightKey, std::size_t, ParticleLightKeyHash> queuedEmitterIndices;
	eastl::hash_map<ParticleLightKey, std::size_t, ParticleLightKeyHash> queuedBillboardIndices;
	std::uint64_t nextParticleLightSequence = 0;
	std::mutex particleLightsQueueMutex;
	std::mutex currentParticleLightsMutex;
	ParticleLightDiagnostics particleLightDiagnostics;

	RE::NiPoint3 eyePositionCached[2]{};
	eastl::hash_map<RE::NiLight*, bool> jsonPlacedLightCache;
	Util::FrameChecker jsonPlacedLightCacheFrameChecker;

	Util::FrameChecker frameChecker;

	virtual void SetupResources() override;
	void CompileComputeShaders();
	virtual void SetupRenderTargetResources() override;
	virtual void Reset() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void RestoreDefaultSettings() override;

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Includes deferred shadow requests in the overview state. */
	bool IsPerformanceToggleEnabled() const override { return GetRequestedPointShadowCorrection() != PointShadowMode::Off || settings.EnableParticleLights || IsContactShadowsRequested() || settings.EnableParticleContactShadows || settings.ShadowCulling.Active() || settings.ShadowCulling.sunRedrawInterval > 1 || settings.SkipRedundantLightAttach; }
	/** Changes effect switches while retaining particle and shadow quality controls. */
	void SetPerformanceToggleEnabled(bool a_enabled) override
	{
		const Settings defaults{};
		SetPointShadowCorrection(a_enabled ? defaults.PointShadowCorrection : PointShadowMode::Off);
		settings.EnableParticleLights = a_enabled && defaults.EnableParticleLights;
		SetContactShadowsEnabled(a_enabled && defaults.EnableContactShadows);
		settings.EnableParticleContactShadows = a_enabled && defaults.EnableParticleContactShadows;
		settings.ShadowCulling.sun = a_enabled && defaults.ShadowCulling.sun;
		settings.ShadowCulling.torch = a_enabled && defaults.ShadowCulling.torch;
		settings.ShadowCulling.actors = a_enabled && defaults.ShadowCulling.actors;
		settings.ShadowCulling.smallActorParts = a_enabled && defaults.ShadowCulling.smallActorParts;
		settings.ShadowCulling.skipFlameEnclosure = a_enabled && defaults.ShadowCulling.skipFlameEnclosure;
		settings.ShadowCulling.carriedLightNearCutoff = a_enabled && defaults.ShadowCulling.carriedLightNearCutoff;
		settings.ShadowCulling.sunRedrawInterval = a_enabled ? defaults.ShadowCulling.sunRedrawInterval : 1;
		settings.SkipRedundantLightAttach = a_enabled && defaults.SkipRedundantLightAttach;
		LightLimitFixDetail::LightAttach::Invalidate();
	}
	virtual bool IsPerformanceCostMeasurementReady() const override;
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return GetEffectivePointShadowCorrection() != PointShadowMode::Off || settings.EnableParticleLights || settings.EnableContactShadows || settings.EnableParticleContactShadows || settings.ShadowCulling.Active() || settings.ShadowCulling.sunRedrawInterval > 1 || settings.SkipRedundantLightAttach; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override
	{
		const Settings defaults{};
		SetPointShadowCorrection(a_enabled ? defaults.PointShadowCorrection : PointShadowMode::Off);
		settings.SkipRedundantLightAttach = a_enabled && defaults.SkipRedundantLightAttach;
		LightLimitFixDetail::LightAttach::Invalidate();
		if (a_enabled) {
			settings.EnableParticleLights = defaults.EnableParticleLights;
			settings.EnableParticleLightsCulling = defaults.EnableParticleLightsCulling;
			settings.EnableParticleLightsDetection = defaults.EnableParticleLightsDetection;
			settings.ParticleClusterThreshold = defaults.ParticleClusterThreshold;
			settings.MaxParticlesPerEmitter = defaults.MaxParticlesPerEmitter;
			settings.MaxParticleDistance = defaults.MaxParticleDistance;
			settings.EnableParticleLightsOptimization = defaults.EnableParticleLightsOptimization;
			SetContactShadowsEnabled(defaults.EnableContactShadows);
			settings.ContactShadowsInteriorsOnly = defaults.ContactShadowsInteriorsOnly;
			settings.EnableParticleContactShadows = defaults.EnableParticleContactShadows;
			settings.ContactShadowQuality = defaults.ContactShadowQuality;
			settings.ContactShadowClusterBudget = defaults.ContactShadowClusterBudget;
			settings.ParticleContactShadowBudget = defaults.ParticleContactShadowBudget;
			settings.StrictContactShadowBudget = defaults.StrictContactShadowBudget;
			settings.ShadowCulling.sun = defaults.ShadowCulling.sun;
			settings.ShadowCulling.torch = defaults.ShadowCulling.torch;
			settings.ShadowCulling.actors = defaults.ShadowCulling.actors;
			settings.ShadowCulling.smallActorParts = defaults.ShadowCulling.smallActorParts;
			settings.ShadowCulling.skipFlameEnclosure = defaults.ShadowCulling.skipFlameEnclosure;
			settings.ShadowCulling.carriedLightNearCutoff = defaults.ShadowCulling.carriedLightNearCutoff;
			settings.ShadowCulling.sunRedrawInterval = defaults.ShadowCulling.sunRedrawInterval;
			return;
		}

		settings.EnableParticleLights = false;
		SetContactShadowsEnabled(false);
		settings.EnableParticleContactShadows = false;
		settings.ShadowCulling.sunRedrawInterval = 1;
		settings.ShadowCulling.sun = settings.ShadowCulling.torch = settings.ShadowCulling.actors = settings.ShadowCulling.smallActorParts = settings.ShadowCulling.skipFlameEnclosure = settings.ShadowCulling.carriedLightNearCutoff = false;
	}
	virtual json CapturePerformanceCostMeasurementState() const override
	{
		return {
			{ "EnableParticleLights", settings.EnableParticleLights },
			{ "EnableParticleLightsCulling", settings.EnableParticleLightsCulling },
			{ "EnableParticleLightsDetection", settings.EnableParticleLightsDetection },
			{ "ParticleClusterThreshold", settings.ParticleClusterThreshold },
			{ "MaxParticlesPerEmitter", settings.MaxParticlesPerEmitter },
			{ "MaxParticleDistance", settings.MaxParticleDistance },
			{ "EnableParticleLightsOptimization", settings.EnableParticleLightsOptimization },
			{ "EnableContactShadows", IsContactShadowsRequested() },
			{ "PointShadowCorrection", GetRequestedPointShadowCorrection() },
			{ "ContactShadowsInteriorsOnly", settings.ContactShadowsInteriorsOnly },
			{ "EnableParticleContactShadows", settings.EnableParticleContactShadows },
			{ "ContactShadowQuality", settings.ContactShadowQuality },
			{ "ContactShadowClusterBudget", settings.ContactShadowClusterBudget },
			{ "ParticleContactShadowBudget", settings.ParticleContactShadowBudget },
			{ "StrictContactShadowBudget", settings.StrictContactShadowBudget },
			{ "ShadowCulling", settings.ShadowCulling },
			{ "SkipRedundantLightAttach", settings.SkipRedundantLightAttach },
			{ "LightAttachRefreshFrames", settings.LightAttachRefreshFrames }
		};
	}
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override
	{
		if (!a_state.is_object())
			return;

		Settings updated = settings;
		updated.PointShadowCorrection = a_state.value("PointShadowCorrection", GetRequestedPointShadowCorrection());
		updated.EnableParticleLights = a_state.value("EnableParticleLights", settings.EnableParticleLights);
		updated.EnableParticleLightsCulling = a_state.value("EnableParticleLightsCulling", settings.EnableParticleLightsCulling);
		updated.EnableParticleLightsDetection = a_state.value("EnableParticleLightsDetection", settings.EnableParticleLightsDetection);
		updated.ParticleClusterThreshold = a_state.value("ParticleClusterThreshold", settings.ParticleClusterThreshold);
		updated.MaxParticlesPerEmitter = a_state.value("MaxParticlesPerEmitter", settings.MaxParticlesPerEmitter);
		updated.MaxParticleDistance = a_state.value("MaxParticleDistance", settings.MaxParticleDistance);
		updated.EnableParticleLightsOptimization = a_state.value("EnableParticleLightsOptimization", settings.EnableParticleLightsOptimization);
		updated.EnableContactShadows = a_state.value("EnableContactShadows", IsContactShadowsRequested());
		updated.ContactShadowsInteriorsOnly = a_state.value("ContactShadowsInteriorsOnly", settings.ContactShadowsInteriorsOnly);
		updated.EnableParticleContactShadows = a_state.value("EnableParticleContactShadows", settings.EnableParticleContactShadows);
		updated.ContactShadowQuality = a_state.value("ContactShadowQuality", settings.ContactShadowQuality);
		updated.ContactShadowClusterBudget = a_state.value("ContactShadowClusterBudget", settings.ContactShadowClusterBudget);
		updated.ParticleContactShadowBudget = a_state.value("ParticleContactShadowBudget", settings.ParticleContactShadowBudget);
		updated.StrictContactShadowBudget = a_state.value("StrictContactShadowBudget", settings.StrictContactShadowBudget);
		if (a_state.contains("ShadowCulling"))
			updated.ShadowCulling = LightLimitFixDetail::ShadowCulling::Parse(a_state.at("ShadowCulling"));
		updated.SkipRedundantLightAttach = a_state.value("SkipRedundantLightAttach", settings.SkipRedundantLightAttach);
		updated.LightAttachRefreshFrames = a_state.value("LightAttachRefreshFrames", settings.LightAttachRefreshFrames);
		ReplaceSettings(std::move(updated));
	}
	virtual void DrawOverlay() override;
	virtual bool IsOverlayVisible() const override { return settings.EnableLightsVisualisation; }

	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;
	virtual void ClearShaderCache() override;

	float CalculateLightDistance(float3 a_lightPosition, float a_radius);
	void AddCachedParticleLights(eastl::vector<LightData>& lightsData, LightLimitFix::LightData& light, const ResolvedBillboardLight* a_billboardLight = nullptr);
	void SetLightPosition(LightLimitFix::LightData& a_light, RE::NiPoint3 a_initialPosition, bool a_cached = true);
	void RefreshJsonPlacedLightCacheFrame();
	bool IsJsonPlacedLight(RE::BSLight* a_bsLight, RE::NiLight* a_niLight);
	void ApplyJsonPlacedLightIntensityScale(
		LightData& a_light,
		RE::BSLight* a_bsLight,
		RE::NiLight* a_niLight,
		bool a_isPortalStrict,
		bool a_isInterior);
	void UpdateLights();
	void UpdateStructure();
	virtual void Prepass() override;

	static inline float3 Saturation(float3 color, float saturation);
	static inline bool IsValidLight(RE::BSLight* a_light);
	static inline bool IsGlobalLight(RE::BSLight* a_light);
	static inline bool RequiresEngineLightPath(RE::BSLight* a_light)
	{
		return a_light &&
		       (a_light->portalStrict || !a_light->portalGraph || a_light->IsShadowLight());
	}
	static inline bool UsesClusteredWaterPath(RE::BSLight* a_light)
	{
		return a_light &&
		       a_light->affectWater &&
		       !RequiresEngineLightPath(a_light);
	}

	struct Settings
	{
		bool EnableLightsVisualisation = false;
		uint LightsVisualisationMode = 0;
		bool EnableParticleLights = true;
		bool EnableParticleLightsCulling = true;
		bool EnableParticleLightsDetection = true;
		float ParticleLightsSaturation = 1.0f;
		float ParticleBrightness = 1.0f;
		float ParticleRadius = 1.0f;
		float BillboardBrightness = 1.0f;
		float BillboardRadius = 1.0f;
		bool UseParticleLights087LegacyMode = false;
		float ParticleClusterThreshold = 32.0f;  // default = previous hardcoded value
		int MaxParticlesPerEmitter = 256;        // max default
		float MaxParticleDistance = 6000.0f;     // distance cutoff for particle lights (in game units)
		bool EnableParticleLightsOptimization = true;
		float JsonPlacedLightIntensity = 1.0f;
		bool JsonPlacedLightsInteriorsOnly = false;
		bool JsonPlacedLightsPortalStrictOnly = false;
		PointShadowMode PointShadowCorrection = PointShadowMode::Off;
		bool EnableContactShadows = false;
		bool ContactShadowsInteriorsOnly = false;
		bool EnableParticleContactShadows = false;
		uint ContactShadowQuality = 1;
		uint ContactShadowClusterBudget = 4;
		uint ParticleContactShadowBudget = 1;
		uint StrictContactShadowBudget = 4;
		LightLimitFixDetail::ShadowCulling::Settings ShadowCulling;
		bool SkipRedundantLightAttach = true;
		int LightAttachRefreshFrames = LightLimitFixDetail::LightAttach::DefaultRefreshFrames;
	};

	uint clusterSize[3] = { 16 };

	Settings settings;

private:
	/** Validate and replace once, preserving both render-owned applied values. */
	void ReplaceSettings(Settings updated);

public:
	bool AddParticleLight(RE::BSRenderPass* a_pass, const ParticleLightReference& a_reference);
	/** Reports whether effect processing requires fresh material admission before drawing. */
	bool CheckParticleLights(RE::BSRenderPass* a_pass, uint32_t a_technique, bool* a_admissionInvalidated = nullptr);
	void PruneParticleLightCache(std::uint32_t a_frame);

	void BSLightingShader_SetupGeometry_Before(RE::BSRenderPass* a_pass);

	void BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights(RE::BSRenderPass* a_pass);

	void BSLightingShader_SetupGeometry_After(RE::BSRenderPass* a_pass);

	LightLimitFixDetail::ParticleLightDetection<CachedParticleLight> particleLightDetection;

	eastl::hash_map<RE::NiNode*, uint8_t> roomNodes;

	float CalculateLuminance(const CachedParticleLight& light, RE::NiPoint3& point);
	void AddParticleLightLuminance(RE::NiPoint3& targetPosition, int& numHits, float& lightLevel);

	struct Hooks
	{
		struct BSLightingShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSEffectShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSWaterShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSParticleShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct AIProcess_CalculateLightValue_GetLuminance
		{
			static float thunk(RE::ShadowSceneNode* shadowSceneNode,
				RE::NiPoint3& targetPosition,
				int& numHits,
				float& sunLightLevel,
				float& lightLevel,
				RE::NiLight& refLight,
				int32_t shadowBitMask);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		template <int N>
		struct ValidLight
		{
			static bool thunk(RE::BSShaderProperty* a_property, RE::BSLight* a_light)
			{
				return a_light &&
				       a_light->light &&
				       func(a_property, a_light) &&
				       LightLimitFix::RequiresEngineLightPath(a_light);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		using ValidLight1 = ValidLight<1>;
		using ValidLight2 = ValidLight<2>;
		using ValidLight3 = ValidLight<3>;

		static void InstallAlphaGeometryGroupGuard();
		static void InstallVRNonShadowCasterLightFlagsGuard();
		static void InstallVRSceneGraphCullingObjectGuard();
		static void InstallVRShadowMapCameraGuard();
		static void InstallVRShadowLightLifetimeGuard();
		/** Skips null VR light entries while preserving native geometry and array cleanup. */
		static void InstallVRLightGeometryUnlinkGuard();
		static void InstallVRRoomLightCullingProcessGuards();
		static void InstallVRRoomLightEntryGuards();
		static void InstallVREffectShaderLightGuards();

		static void Install()
		{
			stl::write_thunk_call<AIProcess_CalculateLightValue_GetLuminance>(
				REL::RelocationID(38900, 39946).address() + REL::Relocate(0x1C9, 0x1D3));
			stl::write_vfunc<0x6, BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
			stl::write_vfunc<0x6, BSEffectShader_SetupGeometry>(RE::VTABLE_BSEffectShader[0]);
			stl::write_vfunc<0x6, BSWaterShader_SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
			stl::write_vfunc<0x6, BSParticleShader_SetupGeometry>(RE::VTABLE_BSParticleShader[0]);
			stl::write_thunk_call<ValidLight1>(REL::RelocationID(100994, 107781).address() + 0x92);
			stl::write_thunk_call<ValidLight2>(REL::RelocationID(100997, 107784).address() + REL::Relocate(0x139, 0x12A, 0x133));
			stl::write_thunk_call<ValidLight3>(REL::RelocationID(101296, 108283).address() + REL::Relocate(0xB7, 0x7E));
			InstallAlphaGeometryGroupGuard();
			InstallVRNonShadowCasterLightFlagsGuard();
			InstallVRSceneGraphCullingObjectGuard();
			InstallVRShadowMapCameraGuard();
			InstallVRShadowLightLifetimeGuard();
			InstallVRLightGeometryUnlinkGuard();
			InstallVRRoomLightCullingProcessGuards();
			InstallVRRoomLightEntryGuards();
			InstallVREffectShaderLightGuards();

			logger::info("[LLF] Installed hooks");
		}
	};

	virtual bool SupportsVR() override { return true; };
	virtual bool IsCore() const override { return true; }

private:
	/** Revoke shader readiness before replacing resources or producer bytecode. */
	void InvalidatePreparedPointLightColours();

	eastl::unique_ptr<Buffer> effectSpotlights;
	eastl::vector<LightLimitFixDetail::EffectSpotlight> effectSpotlightScratch;
	bool effectSpotlightsAvailable = false;
	bool effectSpotlightUploadFailed = false;
	/** Stage a retained native shadow light's cone without changing its opaque shadow-mask ownership. */
	void AddEffectSpotlight(RE::BSShadowLight* a_shadowLight, LightData& a_light);
	/** Upload this frame's cones; failed uploads leave affected spotlights excluded from effects. */
	void UploadEffectSpotlights();

	/** Resolves an eligible effect pass after its caller invalidates material admission. */
	ParticleLightReference GetParticleLightConfigs(RE::BSRenderPass* a_pass, RE::BSEffectShaderProperty* a_shaderProperty);
};

template <>
struct fmt::formatter<LightLimitFix::LightData>
{
	// Presentation format: 'f' - fixed.
	char presentation = 'f';

	// Parses format specifications of the form ['f'].
	constexpr auto parse(format_parse_context& ctx) -> format_parse_context::iterator
	{
		auto it = ctx.begin(), end = ctx.end();
		if (it != end && (*it == 'f'))
			presentation = *it++;

		// Check if reached the end of the range:
		if (it != end && *it != '}')
			throw format_error("invalid format");

		// Return an iterator past the end of the parsed range:
		return it;
	}

	// Formats the point p using the parsed format specification (presentation)
	// stored in this formatter.
	auto format(const LightLimitFix::LightData& l, format_context& ctx) const -> format_context::iterator
	{
		// ctx.out() is an output iterator to write to.
		return fmt::format_to(ctx.out(), "{{address {:x} color {} radius {} posWS {} {}}}",
			reinterpret_cast<uintptr_t>(&l),
			(Vector3)l.color,
			l.radius,
			(Vector3)l.positionWS[0].data, (Vector3)l.positionWS[1].data);
	}
};
