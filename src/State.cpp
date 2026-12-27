#include "State.h"
#include "Diagnostics/PerformanceCostExperiments.h"
#include "FeatureSettingsScope.h"
#include "Features/GrassPlacement.h"
#include "Features/ReverseZ.h"
#include "Features/Skin.h"
#include "Features/UnifiedWater.h"
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
#	include "Diagnostics/NvPerf.h"
#endif
#include "Features/TerrainBlending.h"
#include "Features/TerrainSeams.h"
#include "Features/TextureStreaming.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/EngineStutterMonitor.h"
#	include "Diagnostics/GpuCrashDiagnostics.h"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <DirectXTex.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <RE/B/BGSSaveLoadGame.h>
#include <pystring/pystring.h>

#include "Deferred.h"
#include "EngineFixes/LODBlendRingFix.h"
#include "EngineFixes/SunShadowReceiverFix.h"
#include "EngineFixes/VRRigidMotionHistory.h"
#include "FeatureIssues.h"
#include "Features/AdaptiveBrightness.h"
#include "Features/CSEditor.h"
#include "Features/CloudShadows.h"
#include "Features/DynamicCubemaps.h"
#include "Features/FoveatedCommon.h"
#include "Features/GrassCollision.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/LightAttach.h"
#include "Features/PerformanceOverlay.h"
#include "Features/SnowCover.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainHelper.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Foveation/SettingsKeys.h"
#include "Features/VR.h"
#include "Features/VolumetricLighting.h"
#include "Features/VolumetricShadows.h"
#include "Features/WaterEffects.h"
#include "Features/WeatherPicker.h"
#include "Features/WetnessEffects.h"
#include "Features/Wetterness.h"
#include "Menu.h"
#include "Menu/PerformancePage.h"
#include "Menu/PerformanceProfiles.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "PresetCompatibility.h"
#include "Presets/LookProfiles.h"
#include "Presets/LookSceneRuntime.h"
#include "Presets/ModlistSettings.h"
#include "Profiler.h"
#include "SceneSettingsManager.h"
#include "SettingsMigrations.h"
#include "SettingsOverrideManager.h"
#include "SettingsSerialization.h"
#include "ShaderCache.h"
#include "TruePBR.h"
#include "Utils/FileSystem.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/SettingsOverlay.h"
#include "Utils/SphericalHarmonics.h"
#include "Utils/TracyZones.h"
#include "Utils/UIPreferences.h"
#include "Utils/WorldLoadTransitionPolicy.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"

namespace
{
	struct DrawEventScope
	{
		REX::W32::ComPtr<REX::W32::ID3DUserDefinedAnnotation> annotation;
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
		bool nvPerf = false;
#endif
	};

	struct PerfEventScope : DrawEventScope
	{
#ifdef TRACY_SUPPORT
		TracyCZoneCtx tracyZone{};
		bool tracy = false;
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t crashPass = 0;
#endif
	};

	thread_local std::vector<DrawEventScope> drawEventScopes;
	thread_local std::vector<PerfEventScope> perfEventScopes;
}

namespace
{
	static constexpr std::array<std::string_view, 0> kForcedDisableAtBootFeatures{};

	void OverlayManagedFeatureSettings(json& values, const json& personal, std::string_view feature)
	{
		if (feature != "Upscaling") {
			Presets::Overlay(values, personal);
			return;
		}
		// A complete old mask must migrate before it is reapplied over the first load's
		// hardened compatibility snapshot. Partial edits still inherit their base values.
		static constexpr std::array<std::string_view, 10> legacyGeometryKeys{
			"foveatedCenterArea", "foveatedCenterHorizontalScale",
			"foveatedLeftEyeMaskOffsetX", "foveatedLeftEyeMaskOffsetY",
			"foveatedRightEyeMaskOffsetX", "foveatedRightEyeMaskOffsetY",
			"periphery_taa_center_area", "periphery_taa_outer_scale",
			"periphery_taa_center_blend_feather", "periphery_taa_enable"
		};
		if (!std::ranges::all_of(legacyGeometryKeys, [&](auto key) { return personal.contains(key); })) {
			auto patch = personal;
			if (auto flag = patch.find("foveatedDisableOuterFeather"); flag != patch.end()) {
				const bool requestedHardBoundary = flag->get<bool>();
				if (!requestedHardBoundary && !patch.contains("foveatedMaskSetup") && values.value("foveatedDisableOuterFeather", false)) {
					(void)values.get<Upscaling::Settings>();  // Validate the existing hard snapshot before retaining it.
					*flag = true;
				}
			}
			Presets::Overlay(values, patch);
			return;
		}
		auto source = personal;
		if (!source.contains("foveatedOuterBlendFeather") && values.contains("foveatedOuterBlendFeather"))
			source["foveatedOuterBlendFeather"] = values.at("foveatedOuterBlendFeather");
		const json normalized = source.get<Upscaling::Settings>();
		auto remaining = personal;
		for (const auto key : UpscalingFoveation::kSettingsKeys) {
			if (personal.contains(key) || key == "foveatedDisableOuterFeather" || key == "foveatedMaskSetup") {
				// Replace metadata atomically: a recursive merge could retain a retired legacyTaa snapshot.
				values[std::string(key)] = normalized.at(key);
				remaining.erase(std::string(key));
			}
		}
		Presets::Overlay(values, remaining);
	}

	std::vector<std::string> SaveUserOverrides(const json& a_settings, Feature* a_feature = nullptr)
	{
		std::vector<std::string> failedLayers;
		auto overrideManager = SettingsOverrideManager::GetSingleton();
		if (!overrideManager->IsEnabled() || Presets::LookProfiles::Get().IsManaged())
			return failedLayers;

		for (auto* feature : Feature::GetFeatureList()) {
			if (a_feature && !FeatureSettingsScope::Includes(a_feature->GetName(), feature->GetName()))
				continue;
			std::string featureName = "<unknown>";
			try {
				featureName = feature->GetShortName();
				if (!feature->loaded || (!overrideManager->HasFeatureOverrides(featureName) &&
											(featureName != SettingsMigrations::kAdaptiveBalanceFeatureName || !overrideManager->HasUserOverride(featureName))))
					continue;

				json currentSettings;
				if (a_feature && FeatureSettingsScope::IsPartialSection(a_feature->GetName(), feature->GetName()))
					currentSettings = a_settings.at(feature->GetName());
				else
					feature->SaveBaseSettings(currentSettings);

				const auto overrideSettings =
					overrideManager->GetMergedOverrideSettings(featureName, json::object());
				if (!overrideManager->SaveUserOverride(featureName, currentSettings, overrideSettings))
					failedLayers.push_back(featureName);
			} catch (const std::exception& e) {
				logger::warn("Failed to save user overrides for {}: {}", featureName, e.what());
				failedLayers.push_back(featureName);
			} catch (...) {
				logger::warn("Failed to save user overrides for {} due to an unknown error", featureName);
				failedLayers.push_back(featureName);
			}
		}

		try {
			const auto globalOverrideSettings =
				overrideManager->GetMergedOverrideSettings("Global", json::object());
			if (!overrideManager->SaveUserOverride("Global", a_settings, globalOverrideSettings, a_feature ? a_feature->GetName() : ""))
				failedLayers.emplace_back("Global");
		} catch (const std::exception& e) {
			logger::warn("Failed to save global user overrides: {}", e.what());
			failedLayers.emplace_back("Global");
		} catch (...) {
			logger::warn("Failed to save global user overrides due to an unknown error");
			failedLayers.emplace_back("Global");
		}

		return failedLayers;
	}

	std::string JoinSettingLayerNames(const std::vector<std::string>& a_names)
	{
		std::string result;
		for (const auto& name : a_names) {
			if (!result.empty())
				result += ", ";
			result += name;
		}
		return result;
	}

	void ExtendFrameDeadline(
		std::atomic_uint32_t& a_target,
		uint32_t a_currentFrame,
		uint32_t a_frameCount)
	{
		uint32_t current = a_target.load(std::memory_order_acquire);
		for (;;) {
			const uint32_t extended = Util::WorldLoadTransition::ExtendDeadline(
				current, a_currentFrame, a_frameCount);
			if (extended == current)
				return;
			if (a_target.compare_exchange_weak(
					current,
					extended,
					std::memory_order_acq_rel,
					std::memory_order_acquire)) {
				return;
			}
		}
	}

	void ForceDisableAtBootFeature(json& a_disabledFeaturesJson, std::string_view a_featureName)
	{
		const std::string featureKey(a_featureName);
		if (!a_disabledFeaturesJson.value(featureKey, false)) {
			logger::info("Feature '{}' is force-disabled at boot by this build", a_featureName);
		}
		a_disabledFeaturesJson[featureKey] = true;
	}

	void ApplyDefaultDisableAtBootSettings(json& a_disabledFeaturesJson)
	{
		static constexpr std::pair<std::string_view, bool> defaultDisableAtBootSettings[] = {
			{ "TerrainTessellation", false },
			{ "UnifiedWater", false },
			{ "WaterHorizon", false },
			{ WetnessEffects::kShortName, false }
		};

		for (const auto& [featureName, isDisabled] : defaultDisableAtBootSettings) {
			if constexpr (WetnessEffects::kForceDisableInAIO) {
				if (featureName == WetnessEffects::kShortName) {
					continue;
				}
			}

			const std::string featureKey(featureName);
			if (!a_disabledFeaturesJson.contains(featureKey)) {
				a_disabledFeaturesJson[featureKey] = isDisabled;
				logger::info("Default boot state for '{}' set to {}", featureName, isDisabled ? "Disabled" : "Enabled");
			}
		}
	}

	bool IsForcedDisableAtBootFeature(std::string_view a_featureName)
	{
		if constexpr (WetnessEffects::kForceDisableInAIO) {
			if (a_featureName == WetnessEffects::kShortName) {
				return true;
			}
		}
		return std::ranges::find(kForcedDisableAtBootFeatures, a_featureName) != std::end(kForcedDisableAtBootFeatures);
	}

	void ApplyForcedDisableAtBootSettings(json& a_disabledFeaturesJson)
	{
		// Build-level kill switches: keep features registered for cache/config handling
		// while preventing load, hooks, resources, prepass, and shader defines.
		for (const auto featureName : kForcedDisableAtBootFeatures) {
			ForceDisableAtBootFeature(a_disabledFeaturesJson, featureName);
		}
		if constexpr (WetnessEffects::kForceDisableInAIO) {
			ForceDisableAtBootFeature(a_disabledFeaturesJson, WetnessEffects::kShortName);
		}
	}

	float2 GetMainRenderTargetSize()
	{
		auto* renderer = globals::game::renderer;
		if (!renderer) {
			return {};
		}

		const auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
		if (!main.texture) {
			return {};
		}

		D3D11_TEXTURE2D_DESC texDesc{};
		REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
		return { static_cast<float>(texDesc.Width), static_cast<float>(texDesc.Height) };
	}

	constexpr double kStateDrawPhaseDiagThresholdUs = 500.0;
	constexpr double kStateDrawPhaseDiagSevereThresholdUs = 3000.0;
	constexpr bool kStateDrawPhaseDiagnosticsEnabled = false;

	uint64_t ReadStateDrawDiagCounterTicks()
	{
		LARGE_INTEGER counter{};
		QueryPerformanceCounter(&counter);
		return static_cast<uint64_t>(counter.QuadPart);
	}

	double ConvertStateDrawDiagTicksToMicroseconds(uint64_t a_ticks)
	{
		static const uint64_t frequency = []() {
			LARGE_INTEGER counterFrequency{};
			QueryPerformanceFrequency(&counterFrequency);
			return static_cast<uint64_t>(std::max<LONGLONG>(counterFrequency.QuadPart, 1));
		}();
		return static_cast<double>(a_ticks) * 1000000.0 / static_cast<double>(frequency);
	}

	uint64_t ConvertStateDrawDiagMicrosecondsToTicks(double a_microseconds)
	{
		static const uint64_t frequency = []() {
			LARGE_INTEGER counterFrequency{};
			QueryPerformanceFrequency(&counterFrequency);
			return static_cast<uint64_t>(std::max<LONGLONG>(counterFrequency.QuadPart, 1));
		}();
		return static_cast<uint64_t>(
			std::max(
				1.0,
				a_microseconds * static_cast<double>(frequency) / 1000000.0));
	}

	std::string FormatStateDrawDiagMenus()
	{
		auto* ui = globals::game::ui;
		if (!ui)
			return "none";

		static constexpr std::array<std::string_view, 12> kMenuNames{ {
			"Main Menu",
			"Loading Menu",
			"MapMenu",
			"Journal Menu",
			"StatsMenu",
			"InventoryMenu",
			"MagicMenu",
			"TweenMenu",
			"Dialogue Menu",
			"BarterMenu",
			"ContainerMenu",
			"Crafting Menu",
		} };

		std::string result;
		for (const auto menuName : kMenuNames) {
			if (!ui->IsMenuOpen(menuName.data()))
				continue;

			if (!result.empty())
				result += "|";
			result += menuName;
		}

		return result.empty() ? "none" : result;
	}

	enum class StateDrawPhase : size_t
	{
		Total,
		SceneSettingsUpdate,
		PerfModeRelatch,
		PostLoadRuntimeReset,
		WeatherUpdateFeatures,
		TerrainShaderHacks,
		CloudShadowShaderHacks,
		TerrainHelperResources,
		TruePBRResources,
		VolumetricShadowResources,
		PermutationCBUpdate,
		ShadowDataCopy,
		DebugOverlay,
		Count
	};

#ifdef DEVBENCH_BRIDGE_ENABLED
	constexpr std::array<std::string_view, static_cast<size_t>(StateDrawPhase::Count)> kStateDrawScopeNames{
		"State::Draw", "State::SceneSettingsUpdate", "State::PerfModeRelatch", "State::PostLoadRuntimeReset",
		"WeatherManager::UpdateFeatures", "TerrainBlending::TerrainShaderHacks", "CloudShadows::SkyShaderHacks",
		"TerrainHelper::SetShaderResources", "TruePBR::SetShaderResources", "VolumetricShadows::SetShaderResources",
		"State::PermutationCBUpdate", "State::ShadowDataCopy", "State::DebugOverlay"
	};
#endif

	struct StateDrawPhaseStats
	{
		uint64_t totalTicks = 0;
		uint64_t maxTicks = 0;
		uint32_t calls = 0;
	};

	struct StateDrawPhaseFrameStats
	{
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		std::array<StateDrawPhaseStats, static_cast<size_t>(StateDrawPhase::Count)> phases{};

		void Reset(uint32_t a_frame)
		{
			frame = a_frame;
			phases = {};
		}
	};

	StateDrawPhaseFrameStats g_stateDrawPhaseDiag;

	bool ShouldRecordStateDrawPhaseDiag()
	{
		if constexpr (!kStateDrawPhaseDiagnosticsEnabled) {
			return false;
		} else {
			auto* state = globals::state;
			return globals::game::isVR && state && state->IsDeveloperMode();
		}
	}

	StateDrawPhaseStats& GetStateDrawPhaseStats(StateDrawPhase a_phase)
	{
		return g_stateDrawPhaseDiag.phases[static_cast<size_t>(a_phase)];
	}

	void RecordStateDrawPhase(StateDrawPhase a_phase, uint32_t a_frame, uint64_t a_elapsedTicks)
	{
		if (!a_elapsedTicks)
			return;

		if (g_stateDrawPhaseDiag.frame != a_frame)
			g_stateDrawPhaseDiag.Reset(a_frame);

		auto& stats = GetStateDrawPhaseStats(a_phase);
		stats.totalTicks += a_elapsedTicks;
		stats.maxTicks = std::max(stats.maxTicks, a_elapsedTicks);
		stats.calls++;
	}

	void FlushStateDrawPhaseDiagForNewFrame(uint32_t a_currentFrame)
	{
		if (g_stateDrawPhaseDiag.frame == std::numeric_limits<uint32_t>::max()) {
			g_stateDrawPhaseDiag.Reset(a_currentFrame);
			return;
		}
		if (g_stateDrawPhaseDiag.frame == a_currentFrame)
			return;

		const uint32_t completedFrame = g_stateDrawPhaseDiag.frame;
		const auto& total = GetStateDrawPhaseStats(StateDrawPhase::Total);
		const uint64_t thresholdTicks = ConvertStateDrawDiagMicrosecondsToTicks(kStateDrawPhaseDiagThresholdUs);
		const uint64_t severeThresholdTicks = ConvertStateDrawDiagMicrosecondsToTicks(kStateDrawPhaseDiagSevereThresholdUs);
		const bool shouldLog =
			total.calls > 0 &&
			(total.totalTicks >= thresholdTicks || total.maxTicks >= thresholdTicks);
		if (shouldLog) {
			static uint32_t loggedFrameCount = 0;
			const bool severe = total.totalTicks >= severeThresholdTicks || total.maxTicks >= severeThresholdTicks;
			if (loggedFrameCount < 256 || severe) {
				loggedFrameCount++;
				const auto& scene = GetStateDrawPhaseStats(StateDrawPhase::SceneSettingsUpdate);
				const auto& relatch = GetStateDrawPhaseStats(StateDrawPhase::PerfModeRelatch);
				const auto& postLoad = GetStateDrawPhaseStats(StateDrawPhase::PostLoadRuntimeReset);
				const auto& weather = GetStateDrawPhaseStats(StateDrawPhase::WeatherUpdateFeatures);
				const auto& terrain = GetStateDrawPhaseStats(StateDrawPhase::TerrainShaderHacks);
				const auto& cloud = GetStateDrawPhaseStats(StateDrawPhase::CloudShadowShaderHacks);
				const auto& terrainResources = GetStateDrawPhaseStats(StateDrawPhase::TerrainHelperResources);
				const auto& truePBRResources = GetStateDrawPhaseStats(StateDrawPhase::TruePBRResources);
				const auto& volumetricShadowResources = GetStateDrawPhaseStats(StateDrawPhase::VolumetricShadowResources);
				const auto& permutationUpdate = GetStateDrawPhaseStats(StateDrawPhase::PermutationCBUpdate);
				const auto& shadowCopy = GetStateDrawPhaseStats(StateDrawPhase::ShadowDataCopy);
				const auto& debugOverlay = GetStateDrawPhaseStats(StateDrawPhase::DebugOverlay);
				logger::debug(
					"[CSFramePhase][StateDraw] frame={} menus={} calls={} totalUs={:.2f} maxCallUs={:.2f} sceneUs={:.2f} relatchUs={:.2f} postLoadUs={:.2f} weatherUs={:.2f} terrainUs={:.2f} cloudUs={:.2f} terrainResUs={:.2f} truePBRResUs={:.2f} volShadowResUs={:.2f} permutationUs={:.2f} shadowCopyUs={:.2f} debugUs={:.2f}",
					completedFrame,
					FormatStateDrawDiagMenus(),
					total.calls,
					ConvertStateDrawDiagTicksToMicroseconds(total.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(total.maxTicks),
					ConvertStateDrawDiagTicksToMicroseconds(scene.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(relatch.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(postLoad.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(weather.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(terrain.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(cloud.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(terrainResources.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(truePBRResources.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(volumetricShadowResources.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(permutationUpdate.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(shadowCopy.totalTicks),
					ConvertStateDrawDiagTicksToMicroseconds(debugOverlay.totalTicks));
			}
		}

		g_stateDrawPhaseDiag.Reset(a_currentFrame);
	}

	struct ScopedStateDrawPhaseTimer
	{
		StateDrawPhase phase;
		uint32_t frame = 0;
		uint64_t startTicks = 0;
		bool active = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::optional<CSX::Diagnostics::Stutters::Scope> stutterScope;
#endif

		ScopedStateDrawPhaseTimer(StateDrawPhase a_phase, uint32_t a_frame, bool a_active, [[maybe_unused]] std::string_view a_scopeName = {}) :
			phase(a_phase), frame(a_frame), active(a_active)
		{
			if (active)
				startTicks = ReadStateDrawDiagCounterTicks();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (CSX::Diagnostics::Stutters::CodeEvaluationEnabled())
				stutterScope.emplace(a_scopeName.empty() ? kStateDrawScopeNames[static_cast<size_t>(phase)] : a_scopeName);
#endif
		}

		~ScopedStateDrawPhaseTimer()
		{
			if (!active)
				return;

			const uint64_t endTicks = ReadStateDrawDiagCounterTicks();
			RecordStateDrawPhase(phase, frame, endTicks >= startTicks ? (endTicks - startTicks) : 0);
		}
	};
}

void State::Draw(bool isCompute)
{
#ifdef TRACY_SUPPORT
	const bool emitTracyDrawZones = Util::TracyZones::PerDrawZonesEnabled();
#endif
	CS_DRAW_ZONE(stateDrawZone, "State::Draw", emitTracyDrawZones);
	const bool stateDrawDiagActive = ShouldRecordStateDrawPhaseDiag();
	const uint32_t stateDrawDiagFrame = stateDrawDiagActive ? frameCount : 0;
	if (stateDrawDiagActive)
		FlushStateDrawPhaseDiagForNewFrame(stateDrawDiagFrame);
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool sunGlareDraw = CSX::Diagnostics::Stutters::CodeEvaluationEnabled() && currentShader && currentShader->shaderType.get() == RE::BSShader::Type::Sky &&
	                          (currentPixelDescriptor & 255) == static_cast<std::uint32_t>(SIE::ShaderCache::SkyShaderTechniques::SunGlare);
	// The bound shader is context; this duration belongs to shared state evaluation.
	ScopedStateDrawPhaseTimer stateDrawTotalDiag(StateDrawPhase::Total, stateDrawDiagFrame, stateDrawDiagActive, sunGlareDraw ? "State::Draw[Sky::SunGlare]" : "");
#else
	ScopedStateDrawPhaseTimer stateDrawTotalDiag(StateDrawPhase::Total, stateDrawDiagFrame, stateDrawDiagActive);
#endif

	auto shaderCache = globals::shaderCache;
	auto deferred = globals::deferred;
	auto& terrainBlending = globals::features::terrainBlending;
	auto& terrainHelper = globals::features::terrainHelper;
	auto& cloudShadows = globals::features::cloudShadows;
	auto& csEditor = globals::features::csEditor;
	auto& weatherPicker = globals::features::weatherPicker;
	auto& truePBR = globals::features::truePBR;
	auto& skin = globals::features::skin;
	auto& volumetricShadows = globals::features::volumetricShadows;
	auto context = globals::d3d::context;

	if (shaderCache->IsEnabled()) {
		// Process deferred cell transitions (interior detection)
		{
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::SceneSettingsUpdate, stateDrawDiagFrame, stateDrawDiagActive);
			SceneSettingsManager::GetSingleton()->Update();
		}
		{
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::PerfModeRelatch, stateDrawDiagFrame, stateDrawDiagActive);
			if (globals::game::isVR && globals::features::upscaling.HasPendingPerfModeRenderTargetWork())
				globals::features::upscaling.ApplyPendingPerfModeRenderTargetRecreate("State::Draw");
			shaderCache->ServicePendingDisable();
		}

		if (pendingPostLoadRuntimeReset) {
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::PostLoadRuntimeReset, stateDrawDiagFrame, stateDrawDiagActive);
			globals::OnDataLoaded();
			WeatherManager::GetSingleton()->ClearCache();
			globals::features::lightLimitFix.Reset();
			globals::features::interiorSun.isInteriorWithSun = false;
			globals::features::wetterness.ResetRuntimeStateAfterGameLoad();
			globals::features::snowCover.ResetRuntimeStateAfterGameLoad();
			globals::features::grassCollision.ResetRuntimeStateAfterGameLoad();
			globals::features::skin.ResetRuntimeStateAfterGameLoad();
			globals::features::cloudShadows.ResetRuntimeStateAfterGameLoad();
			pendingPostLoadRuntimeReset = false;
			logger::info("Applied deferred post-load runtime reset");
		}

		if (csEditor.loaded || weatherPicker.loaded) {
			CS_DRAW_ZONE(weatherZone, "WeatherManager::UpdateFeatures", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::WeatherUpdateFeatures, stateDrawDiagFrame, stateDrawDiagActive);
			WeatherManager::GetSingleton()->UpdateFeatures();
		}
		Presets::LookSceneRuntime::Update();

		if (terrainBlending.loaded && terrainBlending.settings.Enabled) {
			CS_DRAW_ZONE(terrainBlendingZone, "TerrainBlending::TerrainShaderHacks", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::TerrainShaderHacks, stateDrawDiagFrame, stateDrawDiagActive);
			terrainBlending.TerrainShaderHacks();
		}

		if (cloudShadows.loaded) {
			CS_DRAW_ZONE(cloudShadowsZone, "CloudShadows::SkyShaderHacks", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::CloudShadowShaderHacks, stateDrawDiagFrame, stateDrawDiagActive);
			cloudShadows.SkyShaderHacks();
		}

		if (terrainHelper.loaded) {
			CS_DRAW_ZONE(terrainHelperZone, "TerrainHelper::SetShaderResources", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::TerrainHelperResources, stateDrawDiagFrame, stateDrawDiagActive);
			terrainHelper.SetShaderResouces(context);
		}

		if (truePBR.loaded) {
			CS_DRAW_ZONE(truePBRZone, "TruePBR::SetShaderResources", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::TruePBRResources, stateDrawDiagFrame, stateDrawDiagActive);
			truePBR.SetShaderResouces(context);
		}

		if (skin.loaded && selectedCustomPixelShaderType == RE::BSShader::Type::Lighting)
			skin.SetShaderResources(context);

		if (volumetricShadows.loaded) {
			CS_DRAW_ZONE(volumetricShadowsZone, "VolumetricShadows::SetShaderResources", emitTracyDrawZones);
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::VolumetricShadowResources, stateDrawDiagFrame, stateDrawDiagActive);
			volumetricShadows.SetShaderResources(context, selectedCustomPixelShaderType);
		}

		if (permutationData != permutationDataPrevious) {
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::PermutationCBUpdate, stateDrawDiagFrame, stateDrawDiagActive);
			permutationCB->Update(permutationData);
			permutationDataPrevious = permutationData;
		}

		if (currentShader && updateShader) {
			if (currentShader->shaderType.get() == RE::BSShader::Type::Utility) {
				if (currentPixelDescriptor & static_cast<uint32_t>(SIE::ShaderCache::UtilityShaderFlags::RenderShadowmask)) {
					ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::ShadowDataCopy, stateDrawDiagFrame, stateDrawDiagActive);
					if (volumetricShadows.loaded)
						volumetricShadows.CopyShadowLightData();
					else
						deferred->CopyShadowData();
				}
			}
		}

		if (currentShader && globals::profiler->HasDrawObservers()) {
			if (auto* shadowState = globals::game::shadowState) {
				const uint32_t depthStencil = globals::game::isVR ? shadowState->GetVRRuntimeData().depthStencil : shadowState->GetRuntimeData().depthStencil;
				const uint32_t renderTarget = static_cast<uint32_t>(globals::game::isVR ? shadowState->GetVRRuntimeData().renderTargets[0] : shadowState->GetRuntimeData().renderTargets[0]);
				const auto cubeTarget = globals::game::isVR ? shadowState->GetVRRuntimeData().cubeMapRenderTarget : shadowState->GetRuntimeData().cubeMapRenderTarget;
				const auto cubeView = globals::game::isVR ? shadowState->GetVRRuntimeData().cubeMapRenderTargetView : shadowState->GetRuntimeData().cubeMapRenderTargetView;
				const uint32_t cubeFace = cubeTarget < RE::RENDER_TARGETS_CUBEMAP::kTOTAL && cubeView < 6 ? cubeView : UINT32_MAX;
				globals::profiler->ObserveDraw(static_cast<uint32_t>(currentShader->shaderType.get()), depthStencil, renderTarget, isCompute, cubeFace);
			}
		}

		if (globals::menu->overlayVisible && globals::features::performanceOverlay.loaded && globals::features::performanceOverlay.IsOverlayVisible()) {
			ScopedStateDrawPhaseTimer phaseDiag(StateDrawPhase::DebugOverlay, stateDrawDiagFrame, stateDrawDiagActive);
			Debug();
		}

		updateShader = false;

		if (!isCompute && currentShader && currentShader->shaderType.get() == RE::BSShader::Type::Sky &&
			techniqueShaderSelection.vertex &&
			(globals::features::reverseZ.IsActive() ||
				(currentVertexDescriptor & 255) == static_cast<uint32_t>(SIE::ShaderCache::SkyShaderTechniques::SunGlare))) {
			const bool isSunGlare = (currentVertexDescriptor & 255) == static_cast<uint32_t>(SIE::ShaderCache::SkyShaderTechniques::SunGlare);
			auto* sky = globals::game::sky;
			const bool sceneDepthValid = isSunGlare && !isMapMenuOpen && !Util::IsInterior() && sky &&
			                             !sky->flags.any(RE::Sky::Flags::kHideSky) &&
			                             !(permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(ExtraShaderDescriptors::IsReflections));
			ID3D11ShaderResourceView* depth = nullptr;
			if (sceneDepthValid && globals::game::renderer) {
				auto& depths = globals::game::renderer->GetDepthStencilData().depthStencils;
				auto readDepth = RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN;
				if (auto* shadowState = globals::game::shadowState) {
					const uint32_t boundDepth = globals::game::isVR ? shadowState->GetVRRuntimeData().depthStencil : shadowState->GetRuntimeData().depthStencil;
					// Glare can write either depth surface; sample the other when its view exists.
					if (boundDepth == RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN && depths[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV)
						readDepth = RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY;
				}
				depth = reinterpret_cast<ID3D11ShaderResourceView*>(depths[readDepth].depthSRV);
			}
			skyShaderBindings.emplace(skyShaderContextCache, context, depth, globals::features::reverseZ.IsActive() ? permutationCB->CB() : nullptr, isSunGlare);
		}
	}
}

void State::Debug()
{
	auto lock = Lock();

	if (frameChecker.IsNewFrame()) {
		// Smooth draw calls and frame times for all shader types
		for (int i = 0; i < magic_enum::enum_integer(RE::BSShader::Type::Total) + 1; ++i) {
			smoothDrawCalls[i] = smoothDrawCalls[i] * static_cast<float>(0.95) + drawCalls[i] * static_cast<float>(0.05);
			smoothFrameTimePerType[i] = smoothFrameTimePerType[i] * static_cast<float>(0.95) + frameTimePerType[i] * static_cast<float>(0.05);
		}
		// Reset counters for next frame
		for (auto& c : drawCalls)
			c = 0;
		for (auto& ft : frameTimePerType)
			ft = 0.0f;

		// Reset active shader tracking for developer mode
		globals::shaderCache->ResetFrameShaderTracking();

		// Start timing for this frame
		if (frameTimingFrequency.QuadPart == 0) {
			QueryPerformanceFrequency(&frameTimingFrequency);
		}
		QueryPerformanceCounter(&frameStartTime);
		frameTimingActive = true;
	}

	// Track time for current shader type if timing is active
	if (frameTimingActive && currentShader) {
		LARGE_INTEGER currentTime;
		QueryPerformanceCounter(&currentTime);

		// Calculate elapsed time in milliseconds
		float elapsed = (currentTime.QuadPart - frameStartTime.QuadPart) * 1000.0f / frameTimingFrequency.QuadPart;

		// Add elapsed time to the current shader type
		frameTimePerType[magic_enum::enum_integer(currentShader->shaderType.get())] += elapsed;
		frameTimePerType[magic_enum::enum_integer(RE::BSShader::Type::Total)] += elapsed;

		// Update start time for next measurement
		frameStartTime = currentTime;
	}

	if (currentShader) {
		drawCalls[magic_enum::enum_integer(currentShader->shaderType.get())]++;
		drawCalls[magic_enum::enum_integer(RE::BSShader::Type::Total)]++;
	}

	if (currentShader && updateShader && drawAnnotationsActive) {
		// Per-draw annotations must remain capture-only. Dynamic Tracy zones allocate
		// a source location for every draw and cannot be sustained at this frequency.
		BeginDrawEvent("Draw: CS {}::{:x}::{}", magic_enum::enum_name(currentShader->shaderType.get()), permutationData.PixelShaderDescriptor, currentShader->fxpFilename);
		if (PerfMarkersConsumed())
			SetPerfMarker("Defines: {}", SIE::ShaderCache::GetDefinesString(*currentShader, permutationData.PixelShaderDescriptor));
		EndDrawEvent();
	}
}

bool State::IsSaveLoadSafeModeActive() const
{
	return saveLoadSafeModeActive.load(std::memory_order_acquire);
}

bool State::IsWorldLoadTransitionActive() const
{
	return worldLoadTransitionActive.load(std::memory_order_acquire);
}

bool State::IsEngineSaveLoadActivityActive() const
{
	return engineSaveLoadActivityActive.load(std::memory_order_acquire);
}

bool State::IsEngineSaveLoadKnownIdle() const
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	return engineSaveLoadActivityKnown && !IsEngineSaveLoadActivityActive();
}

uint64_t State::GetOrdinarySaveRenderRecoveryToken() const
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint64_t recoveryState = saveLoadRenderRecoveryState;
	if ((recoveryState & kSaveLoadRenderRecoverySourceMask) !=
			static_cast<uint64_t>(SaveLoadRenderRecoverySource::OrdinarySave) ||
		!engineSaveLoadActivityKnown ||
		IsEngineSaveLoadActivityActive()) {
		return 0;
	}
	return recoveryState;
}

bool State::IsPersistentMutationBlocked() const
{
	return persistentMutationBlocked.load(std::memory_order_acquire);
}

void State::RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource a_source)
{
	const auto previousSource = static_cast<SaveLoadRenderRecoverySource>(
		saveLoadRenderRecoveryState & kSaveLoadRenderRecoverySourceMask);
	const auto source = previousSource == SaveLoadRenderRecoverySource::Other ?
	                        SaveLoadRenderRecoverySource::Other :
	                        a_source;
	const uint64_t nextGeneration =
		(saveLoadRenderRecoveryState & ~kSaveLoadRenderRecoverySourceMask) + kSaveLoadRenderRecoverySourceMask + 1;
	saveLoadRenderRecoveryState = nextGeneration | static_cast<uint64_t>(source);
}

void State::NotifyOrdinarySave(uint32_t a_currentFrame)
{
	ExtendSaveGamePersistenceSafeMode(a_currentFrame, kSaveLoadSafeModeGraceFrames);
}

void State::BeginSaveLoadSafeMode(uint32_t a_currentFrame)
{
	LightLimitFixDetail::LightAttach::Invalidate();
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint32_t currentFrame = a_currentFrame != 0 ? a_currentFrame : std::max(frameCount, 1u);
	worldLoadTransitionStartFrame.store(currentFrame, std::memory_order_release);
	worldLoadTransitionEndFrame.store(0, std::memory_order_release);
	worldLoadTransitionActive.store(true, std::memory_order_release);
	saveLoadSafeModeStartFrame.store(currentFrame, std::memory_order_release);
	saveLoadSafeModeEndFrame.store(0, std::memory_order_release);
	if (globals::shaderCache)
		globals::shaderCache->SetSaveLoadDiskPersistenceBlocked(true);
	saveLoadSafeModeActive.store(true, std::memory_order_release);
	persistentMutationBlocked.store(true, std::memory_order_release);
	RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource::Other);
}

void State::ExtendSaveLoadSafeMode(uint32_t a_currentFrame, uint32_t a_frameCount)
{
	LightLimitFixDetail::LightAttach::Invalidate();
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint32_t currentFrame = a_currentFrame != 0 ? a_currentFrame : std::max(frameCount, 1u);
	if (worldLoadTransitionStartFrame.load(std::memory_order_acquire) == 0)
		worldLoadTransitionStartFrame.store(currentFrame, std::memory_order_release);
	ExtendFrameDeadline(worldLoadTransitionEndFrame, currentFrame, a_frameCount);
	worldLoadTransitionActive.store(true, std::memory_order_release);
	ExtendSaveLoadSafeModeImpl(currentFrame, a_frameCount);
	RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource::Other);
}

void State::ExtendSaveGamePersistenceSafeMode(uint32_t a_currentFrame, uint32_t a_frameCount)
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	ExtendSaveLoadSafeModeImpl(a_currentFrame, a_frameCount);
	RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource::OrdinarySave);
}

void State::ExtendSaveLoadSafeModeImpl(uint32_t a_currentFrame, uint32_t a_frameCount)
{
	const uint32_t currentFrame = a_currentFrame != 0 ? a_currentFrame : std::max(frameCount, 1u);
	if (saveLoadSafeModeStartFrame.load(std::memory_order_acquire) == 0) {
		saveLoadSafeModeStartFrame.store(currentFrame, std::memory_order_release);
	}
	ExtendFrameDeadline(saveLoadSafeModeEndFrame, currentFrame, a_frameCount);
	if (globals::shaderCache)
		globals::shaderCache->SetSaveLoadDiskPersistenceBlocked(true);
	saveLoadSafeModeActive.store(true, std::memory_order_release);
	persistentMutationBlocked.store(true, std::memory_order_release);
}

void State::BeginPersistentMutationBlock(uint32_t a_currentFrame, uint32_t a_frameCount)
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint32_t currentFrame = a_currentFrame != 0 ? a_currentFrame : std::max(frameCount, 1u);
	ExtendFrameDeadline(persistentMutationBlockEndFrame, currentFrame, a_frameCount);
	persistentMutationBlocked.store(true, std::memory_order_release);
}

void State::ExtendPersistentMutationBlock(uint32_t a_currentFrame, uint32_t a_frameCount)
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint32_t currentFrame = a_currentFrame != 0 ? a_currentFrame : std::max(frameCount, 1u);
	ExtendFrameDeadline(persistentMutationBlockEndFrame, currentFrame, a_frameCount);
	persistentMutationBlocked.store(true, std::memory_order_release);
}

void State::UpdateSaveLoadSafeMode()
{
	std::lock_guard lock(saveLoadSafeModeMutex);
	const uint32_t currentFrame = std::max(frameCount, 1u);
	bool safeModeActive = saveLoadSafeModeActive.load(std::memory_order_acquire);
	const bool wasSafeModeActive = safeModeActive;

	bool engineStateKnown = false;
	Util::WorldLoadTransition::EngineSignals engineSignals;
	if (auto* saveLoad = RE::BGSSaveLoadGame::GetSingleton()) {
		engineStateKnown = true;
		engineSignals = {
			.loading = saveLoad->GetSaveGameLoading(),
			.saving = saveLoad->GetSaveGameSaving(),
			.initializingForms = saveLoad->GetInitingForms(),
			.deferredFormInitialization = saveLoad->GetDeferInitForms(),
			.positioningPlayer = saveLoad->GetPositioningPlayerCharacter(),
		};
	}
	const bool engineSaving = engineSignals.saving;
	const bool engineLoadingOrInitializing = engineSignals.ReplacesWorldState();
	const bool engineSaveLoadActive = engineSignals.RequiresPersistenceGuard();
	engineSaveLoadActivityActive.store(
		engineSaveLoadActive,
		std::memory_order_release);
	engineSaveLoadActivityKnown = engineStateKnown;
	const bool ordinarySaveRecoveryUnsafe = !engineStateKnown ||
	                                        engineLoadingOrInitializing || IsMainOrLoadingMenuOpen() || pendingPostLoadRuntimeReset;
	if (ordinarySaveRecoveryUnsafe) {
		LightLimitFixDetail::LightAttach::Invalidate();
		RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource::Other);
	} else if (engineSaving && !engineSavingWasActive) {
		RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource::OrdinarySave);
	}
	engineSavingWasActive = engineSaving;

	{
		const auto worldTransition = Util::WorldLoadTransition::Advance(
			{
				.active = worldLoadTransitionActive.load(std::memory_order_acquire),
				.startFrame = worldLoadTransitionStartFrame.load(std::memory_order_acquire),
				.endFrame = worldLoadTransitionEndFrame.load(std::memory_order_acquire),
			},
			engineSignals,
			currentFrame,
			kSaveLoadSafeModeGraceFrames,
			kSaveLoadSafeModeFallbackFrames);
		worldLoadTransitionStartFrame.store(worldTransition.startFrame, std::memory_order_release);
		worldLoadTransitionEndFrame.store(worldTransition.endFrame, std::memory_order_release);
		worldLoadTransitionActive.store(worldTransition.active, std::memory_order_release);
	}

	if (engineSaveLoadActive) {
		if (!safeModeActive) {
			if (globals::shaderCache)
				globals::shaderCache->SetSaveLoadDiskPersistenceBlocked(true);
			saveLoadSafeModeStartFrame.store(currentFrame, std::memory_order_release);
		}
		ExtendFrameDeadline(
			saveLoadSafeModeEndFrame,
			currentFrame,
			kSaveLoadSafeModeGraceFrames);
		safeModeActive = true;
		saveLoadSafeModeActive.store(true, std::memory_order_release);
	} else if (safeModeActive) {
		const uint32_t endFrame = saveLoadSafeModeEndFrame.load(std::memory_order_acquire);
		if (endFrame != 0) {
			if (Util::WorldLoadTransition::ReachedDeadline(currentFrame, endFrame)) {
				safeModeActive = false;
				saveLoadSafeModeActive.store(false, std::memory_order_release);
				saveLoadSafeModeStartFrame.store(0, std::memory_order_release);
				saveLoadSafeModeEndFrame.store(0, std::memory_order_release);
			}
		} else {
			const uint32_t startFrame = saveLoadSafeModeStartFrame.load(std::memory_order_acquire);
			if (startFrame != 0 && currentFrame - startFrame >= kSaveLoadSafeModeFallbackFrames) {
				logger::warn("Save/load safe mode timed out after {} frames without a completion event", currentFrame - startFrame);
				safeModeActive = false;
				saveLoadSafeModeActive.store(false, std::memory_order_release);
				saveLoadSafeModeStartFrame.store(0, std::memory_order_release);
				saveLoadSafeModeEndFrame.store(0, std::memory_order_release);
			}
		}
	}

	uint32_t mutationBlockEndFrame = persistentMutationBlockEndFrame.load(std::memory_order_acquire);
	if (mutationBlockEndFrame != 0 &&
		Util::WorldLoadTransition::ReachedDeadline(currentFrame, mutationBlockEndFrame)) {
		persistentMutationBlockEndFrame.store(0, std::memory_order_release);
		mutationBlockEndFrame = 0;
	}

	const bool mutationGraceActive =
		mutationBlockEndFrame != 0 &&
		!Util::WorldLoadTransition::ReachedDeadline(currentFrame, mutationBlockEndFrame);
	persistentMutationBlocked.store(safeModeActive || mutationGraceActive, std::memory_order_release);

	if (wasSafeModeActive && !safeModeActive && globals::shaderCache)
		globals::shaderCache->SetSaveLoadDiskPersistenceBlocked(false);

	if (!safeModeActive && !ordinarySaveRecoveryUnsafe) {
		saveLoadRenderRecoveryState &= ~kSaveLoadRenderRecoverySourceMask;
	}
}

void State::Reset()
{
	RestoreSkyShaderBindings();
	techniqueShaderSelection = {};
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::PerformanceCosts::ProcessPendingChanges();
#endif
	selectedCustomPixelShaderType = RE::BSShader::Type::None;
	if (globals::game::isVR)
		globals::profiler->EndFrame(frameCount);

	// Reset callbacks need current menu transitions, without repeating fixed-string lookups.
	if (auto ui = globals::game::ui) {
		isMainMenuOpen = ui->IsMenuOpen(RE::MainMenu::MENU_NAME);
		isLoadingMenuOpen = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
		isMapMenuOpen = ui->IsMenuOpen(RE::MapMenu::MENU_NAME);
	} else {
		isMainMenuOpen = false;
		isLoadingMenuOpen = false;
		isMapMenuOpen = false;
	}

	Feature::ForEachLoadedFeature("Reset", [](Feature* feature) { feature->Reset(); });
	const auto& terrain = globals::features::terrainBlending;
	const auto& pbr = globals::features::truePBR;
	TerrainSeams::GetInstance().Update(terrain.loaded && terrain.settings.Enabled && terrain.settings.LandscapeSeams &&
									   pbr.loaded && pbr.settings.Enabled && globals::shaderCache->IsEnabled());
	if (auto ui = globals::game::ui; ui && !ui->GameIsPaused())
		timer += RE::GetSecondsSinceLastFrame();

	lastModifiedPixelDescriptor = 0;
	lastModifiedVertexDescriptor = 0;
	lastPixelDescriptor = 0;
	lastVertexDescriptor = 0;
	std::memset(&permutationDataPrevious, 0xFF, sizeof(PermutationCB));
	frameCount++;
	frameCountAtomic.store(frameCount, std::memory_order_relaxed);
	if (globals::game::isVR)
		VRRigidMotionHistory::Reset(frameCount, IsMainOrLoadingMenuOpen() || IsWorldLoadTransitionActive());
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::GpuCrash::Checkpoint("Frame::Reset");
#endif
	UpdateSaveLoadSafeMode();
	GrassPlacement::UpdateFrame();
	LODBlendRingFix::GetInstance().Update();
	SunShadowReceiver::Update();

	globals::shaderCache->TickActiveShaderCapture(globals::menu && globals::menu->IsEnabled);
	globals::shaderCache->ProcessPendingClear();

	if (auto* imageSpaceManager = RE::ImageSpaceManager::GetSingleton()) {
		GET_INSTANCE_MEMBER(BSImagespaceShaderApplyReflections, imageSpaceManager);

		// Disable reflections being applied to things other than water
		if (BSImagespaceShaderApplyReflections.get()) {
			BSImagespaceShaderApplyReflections->active = false;
		}
	}

	// Disable "improved" snow shader, unsupported
	if (!globals::game::isVR) {
		static RE::Setting* improvedSnow = nullptr;
		if (!improvedSnow)
			improvedSnow = RE::GetINISetting("bEnableImprovedSnow:Display");
		if (improvedSnow)
			improvedSnow->data.b = false;
	}

	activeReflections = false;
}

void State::Setup()
{
	const uint64_t publicationGeneration =
		BeginRenderTargetResourcePublication();
	MenuUI::PerformancePage::ApplyStartupDefaults();
	SetupResources();

	// Probe typed UAV load support before features set up their resources, so any
	// gating logic that wants to read the log can run during feature SetupResources.
	CheckTypedUAVLoadSupport();

	uint32_t loadedFeatureSetupCount = 0;
	Feature::ForEachLoadedFeature("SetupResources", [&](Feature* feature) {
		feature->SetupResources();
		++loadedFeatureSetupCount;
	});
	globals::deferred->SetupResources();
	CompleteRenderTargetResourcePublication(
		publicationGeneration,
		loadedFeatureSetupCount);

	// Load per-weather settings after features are setup
	WeatherManager::GetSingleton()->LoadPerWeatherSettingsFromDisk();

	// Load scene-specific settings (Interior Only, etc.)
	SceneSettingsManager::GetSingleton()->LoadAll();
}

void State::SetupRenderTargetResources()
{
	const bool stateResourcesMissing =
		!permutationCB ||
		!sharedDataCB ||
		!featureDataCB;
	const bool d3dDeviceChanged =
		setupResourcesDevice != globals::d3d::device ||
		setupResourcesContext != globals::d3d::context;

	if (stateResourcesMissing || d3dDeviceChanged) {
		Setup();
		return;
	}
	const uint64_t publicationGeneration =
		BeginRenderTargetResourcePublication();

	const auto mainRenderTargetSize = GetMainRenderTargetSize();
	if (mainRenderTargetSize.x > 0.0f && mainRenderTargetSize.y > 0.0f) {
		screenSize = mainRenderTargetSize;
	}
	featureLevel = globals::d3d::device->GetFeatureLevel();

	// VR render-scale relatch only needs resources tied to recreated render targets.
	// Keep disk/world discovery and full feature setup on State::Setup().
	uint32_t loadedFeatureSetupCount = 0;
	Feature::ForEachLoadedFeature("SetupRenderTargetResources", [&](Feature* feature) {
		feature->SetupRenderTargetResources();
		++loadedFeatureSetupCount;
	});
	globals::deferred->SetupResources();
	CompleteRenderTargetResourcePublication(
		publicationGeneration,
		loadedFeatureSetupCount);
}

uint64_t State::BeginRenderTargetResourcePublication() noexcept
{
	const uint64_t previousGeneration =
		renderTargetResourcePublicationGeneration.fetch_add(
			1,
			std::memory_order_acq_rel);
	return previousGeneration + 1;
}

void State::InvalidateRenderTargetResourcePublication() noexcept
{
	(void)BeginRenderTargetResourcePublication();
}

void State::CompleteRenderTargetResourcePublication(
	uint64_t a_generation,
	uint32_t a_loadedFeatureSetupCount)
{
	// The publication proves only the coordinated setup boundary: every loaded
	// feature callback returned and Deferred completed for this main-target size.
	// Exact required engine targets remain validated by the render-scale probe;
	// optional feature degradation remains owned by each feature.
	if (a_generation == 0 ||
		a_generation != renderTargetResourcePublicationGeneration.load(
							std::memory_order_acquire)) {
		return;
	}

	const auto mainRenderTargetSize = GetMainRenderTargetSize();
	const uint32_t width = mainRenderTargetSize.x > 0.0f ?
	                           static_cast<uint32_t>(mainRenderTargetSize.x) :
	                           0u;
	const uint32_t height = mainRenderTargetSize.y > 0.0f ?
	                            static_cast<uint32_t>(mainRenderTargetSize.y) :
	                            0u;
	auto publication = std::make_shared<RenderTargetResourcePublication>();
	publication->generation = a_generation;
	publication->width = width;
	publication->height = height;
	publication->loadedFeatureSetupCount = a_loadedFeatureSetupCount;
	publication->device = globals::d3d::device;
	publication->context = globals::d3d::context;
	publication->deferredSetupAcknowledged = true;
	publication->complete =
		width != 0 &&
		height != 0 &&
		publication->device != nullptr &&
		publication->context != nullptr &&
		publication->device == setupResourcesDevice &&
		publication->context == setupResourcesContext &&
		publication->deferredSetupAcknowledged;
	std::shared_ptr<const RenderTargetResourcePublication> completedPublication =
		std::move(publication);
	auto observedPublication = GetRenderTargetResourcePublication();
	while (true) {
		if (a_generation != renderTargetResourcePublicationGeneration.load(
								std::memory_order_acquire)) {
			return;
		}
		if (observedPublication &&
			observedPublication->generation >= a_generation) {
			return;
		}
		if (renderTargetResourcePublication.compare_exchange_weak(
				observedPublication,
				completedPublication,
				std::memory_order_release,
				std::memory_order_acquire)) {
			break;
		}
	}
	if (a_generation == renderTargetResourcePublicationGeneration.load(
							std::memory_order_acquire)) {
		completedRenderTargetResourcePublicationGeneration.store(
			a_generation,
			std::memory_order_release);
	}
}

uint64_t State::GetCompletedRenderTargetResourcePublicationGeneration() const
{
	const auto publication = GetRenderTargetResourcePublication();
	if (!publication || !publication->complete)
		return 0u;

	const uint64_t generation = publication->generation;
	const bool isCurrent =
		generation != 0 &&
		generation == renderTargetResourcePublicationGeneration.load(
						  std::memory_order_acquire) &&
		generation == completedRenderTargetResourcePublicationGeneration.load(
						  std::memory_order_acquire);
	return isCurrent ? generation : 0u;
}

bool State::HasCompleteRenderTargetResourcePublication(
	uint32_t a_width,
	uint32_t a_height) const
{
	return GetRenderTargetResourcePublicationDiagnostics(a_width, a_height).current;
}

State::RenderTargetResourcePublicationDiagnostics State::GetRenderTargetResourcePublicationDiagnostics(
	uint32_t a_expectedWidth,
	uint32_t a_expectedHeight) const noexcept
{
	RenderTargetResourcePublicationDiagnostics diagnostics{
		.expectedWidth = a_expectedWidth,
		.expectedHeight = a_expectedHeight,
		.evaluated = true,
	};
	const auto publication = GetRenderTargetResourcePublication();
	diagnostics.currentGeneration = renderTargetResourcePublicationGeneration.load(
		std::memory_order_acquire);
	diagnostics.completedGeneration = completedRenderTargetResourcePublicationGeneration.load(
		std::memory_order_acquire);
	if (!publication)
		return diagnostics;

	diagnostics.publishedGeneration = publication->generation;
	diagnostics.publishedWidth = publication->width;
	diagnostics.publishedHeight = publication->height;
	diagnostics.loadedFeatureSetupCount = publication->loadedFeatureSetupCount;
	diagnostics.present = publication->generation != 0;
	diagnostics.complete = publication->complete;
	diagnostics.deferredSetupAcknowledged = publication->deferredSetupAcknowledged;
	diagnostics.generationMatchesCurrent =
		diagnostics.present &&
		publication->generation == diagnostics.currentGeneration;
	diagnostics.generationMatchesCompleted =
		diagnostics.present &&
		publication->generation == diagnostics.completedGeneration;
	diagnostics.dimensionsMatch = diagnostics.present &&
	                              publication->width == a_expectedWidth &&
	                              publication->height == a_expectedHeight;
	diagnostics.deviceMatches = diagnostics.present &&
	                            publication->device != nullptr &&
	                            publication->device == globals::d3d::device;
	diagnostics.contextMatches = diagnostics.present &&
	                             publication->context != nullptr &&
	                             publication->context == globals::d3d::context;
	diagnostics.current = diagnostics.complete &&
	                      diagnostics.generationMatchesCurrent &&
	                      diagnostics.generationMatchesCompleted &&
	                      diagnostics.dimensionsMatch &&
	                      diagnostics.deviceMatches &&
	                      diagnostics.contextMatches;
	return diagnostics;
}

State::RenderTargetResourcePublicationDiagnostics
State::GetCurrentMainRenderTargetResourcePublicationDiagnostics() const noexcept
{
	const auto mainRenderTargetSize = GetMainRenderTargetSize();
	const uint32_t width = mainRenderTargetSize.x > 0.0f ?
	                           static_cast<uint32_t>(mainRenderTargetSize.x) :
	                           0u;
	const uint32_t height = mainRenderTargetSize.y > 0.0f ?
	                            static_cast<uint32_t>(mainRenderTargetSize.y) :
	                            0u;
	return GetRenderTargetResourcePublicationDiagnostics(width, height);
}

static std::filesystem::path GetConfigPath(State::ConfigMode a_configMode)
{
	switch (a_configMode) {
	case State::ConfigMode::USER:
		return Util::PathHelpers::GetSettingsUserPath();
	case State::ConfigMode::TEST:
		return Util::PathHelpers::GetSettingsTestPath();
	case State::ConfigMode::THEME:
		return Util::PathHelpers::GetSettingsThemePath();
	case State::ConfigMode::DEFAULT:
	default:
		return Util::PathHelpers::GetSettingsDefaultPath();
	}
}

bool State::CaptureSettingsSnapshot(json& a_settings, std::string& a_error)
{
	a_error.clear();
	try {
		json snapshot = json::object();
		for (const auto mode : { ConfigMode::DEFAULT, ConfigMode::USER }) {
			json saved;
			const auto read = Util::FileHelpers::ReadJsonFile(GetConfigPath(mode), saved, a_error);
			if (read == Util::FileHelpers::JsonFileReadResult::Error || (read == Util::FileHelpers::JsonFileReadResult::Success && !saved.is_object())) {
				if (a_error.empty())
					a_error = "The saved settings document is invalid.";
				return false;
			}
			if (read == Util::FileHelpers::JsonFileReadResult::Success)
				Presets::Overlay(snapshot, saved);
		}
		SaveToJson(snapshot, false);
		// A preset must not recursively contain its own saved profile.
		snapshot.erase("Performance Profiles");
		snapshot.erase("Performance Selection");
		a_settings = std::move(snapshot);
		return true;
	} catch (const std::exception& error) {
		a_error = error.what();
		return false;
	}
}

bool State::ApplySettingsSnapshot(const json& a_settings, std::string& a_error)
{
	a_error.clear();
	if (!PerformanceProfiles::ValidateSnapshot(a_settings)) {
		a_error = "The preset settings are invalid.";
		return false;
	}
	if (IsPersistentMutationBlocked() || PerformanceTuningRenderer::BlocksSettingsInteraction()) {
		a_error = "Wait for loading, saving and measurements to finish before applying this preset.";
		return false;
	}
	if (!globals::menu->PrepareSettingsMutation()) {
		a_error = "Could not preserve the saved settings baseline.";
		return false;
	}
	json previous;
	if (!CaptureSettingsSnapshot(previous, a_error))
		return false;
	if (!Presets::ValidatePatch(Presets::Difference(a_settings, previous), previous, a_error, "", Presets::ValidationMode::SettingsSnapshot))
		return false;
	auto desired = previous;
	Presets::Overlay(desired, a_settings);
	const auto changed = [&](const char* key) { return desired.contains(key) && (!previous.contains(key) || desired[key] != previous[key]); };
	const bool coreChanged = changed("Menu") || changed("General") || changed("Advanced") || changed("Replace Original Shaders");
	const bool startupChanged = changed("Disable at Boot");
	const bool lookChanged = changed("Presets");
	std::vector<Feature*> targets;
	for (auto* feature : Feature::GetFeatureList()) {
		const auto name = feature->GetName();
		if (!feature->loaded || !feature->HasFeatureSettings() || !desired.contains(name) ||
			(!changed(name.c_str()) && !(lookChanged && a_settings.contains(name))))
			continue;
		if (const auto* reason = PerformanceTuningRenderer::GetFeatureSceneControlBlockReason(feature)) {
			a_error = name + ": " + reason;
			return false;
		}
		targets.push_back(feature);
	}
	json defaults;
	if (lookChanged && Util::FileHelpers::ReadJsonFile(GetConfigPath(ConfigMode::DEFAULT), defaults, a_error) == Util::FileHelpers::JsonFileReadResult::Error)
		return false;
	const auto previousRetained = appliedPresetSettings;
	const auto previousHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
	const auto applyCore = [&](json settings) {
		if (coreChanged) {
			MenuUI::PerformancePage::Save(settings);
			LoadFromJson(settings, false);
		}
		if (startupChanged && settings.contains("Disable at Boot")) {
			auto disabled = settings.at("Disable at Boot");
			ApplyDefaultDisableAtBootSettings(disabled);
			ApplyForcedDisableAtBootSettings(disabled);
			decltype(disabledFeatures) candidate;
			for (const auto& [name, value] : disabled.items()) {
				if (!value.is_boolean())
					throw std::runtime_error("Invalid startup feature switch: " + name);
				candidate[name] = value.get<bool>();
			}
			disabledFeatures = std::move(candidate);
		}
	};
	const auto applyLook = [&](const json& settings) {
		if (!lookChanged)
			return;
		Presets::LookProfiles::Get().Load(defaults, settings, false);
		if (!Presets::LookProfiles::Get().GetLoadError().empty())
			throw std::runtime_error(Presets::LookProfiles::Get().GetLoadError());
	};
	const auto applyFeature = [&](Feature* feature, const json& settings) {
		auto values = settings.at(feature->GetName());
		feature->LoadSettings(values);
		WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(feature->GetShortName());
	};
	SceneSettingsManager::BaseSettingsScope scope;
	try {
		applyCore(desired);
		applyLook(desired);
		// Explicit profile values take precedence over the Look's saved appearance edits.
		for (auto* feature : targets)
			applyFeature(feature, desired);
		auto history = previousHistory;
		for (auto* feature : targets)
			history.erase(feature->GetShortName());
		PerformanceTuningRenderer::RestoreFeatureToggleHistory(history);
		if (!targets.empty())
			PerformanceTuningRenderer::NotifyFeatureSettingsChanged(targets.front());
		WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
		appliedPresetSettings = desired;
		for (const auto* key : { "Menu", "General", "Advanced", "Replace Original Shaders", "Disable at Boot", "Version", "Performance Profiles", "Performance Selection" })
			appliedPresetSettings.erase(key);
		for (auto* feature : Feature::GetFeatureList())
			if (feature->loaded && feature->HasFeatureSettings())
				appliedPresetSettings.erase(feature->GetName());
		scope.Finish();
		WeatherManager::GetSingleton()->RefreshFeatureOverrides();
		globals::menu->RequestSettingsDirtyCheck();
		return true;
	} catch (const std::exception& error) {
		a_error = error.what();
	} catch (...) {
		a_error = "The preset failed unexpectedly.";
	}
	const auto restore = [&](const auto& action) {
		try {
			action();
		} catch (const std::exception& failure) {
			a_error += std::string("; restoring previous settings also failed: ") + failure.what();
		} catch (...) {
			a_error += "; restoring previous settings also failed unexpectedly";
		}
	};
	restore([&] {
		SceneSettingsManager::BaseSettingsScope rollbackScope;
		restore([&] { applyCore(previous); });
		restore([&] { applyLook(previous); });
		for (auto it = targets.rbegin(); it != targets.rend(); ++it)
			restore([&] { applyFeature(*it, previous); });
		appliedPresetSettings = previousRetained;
		PerformanceTuningRenderer::RestoreFeatureToggleHistory(previousHistory);
		WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
		rollbackScope.Finish();
		scope.Finish();
		WeatherManager::GetSingleton()->RefreshFeatureOverrides();
	});
	globals::menu->RequestSettingsDirtyCheck();
	return false;
}

bool State::RestoreDefaultSettings(std::string& a_error)
{
	a_error.clear();
	if (!globals::menu || !globals::shaderCache) {
		a_error = "Settings are not ready to restore defaults.";
		return false;
	}
	if (IsPersistentMutationBlocked() || PerformanceTuningRenderer::BlocksSettingsInteraction()) {
		a_error = "Defaults were not restored. Finish the current save, load or performance comparison first.";
		return false;
	}
	json defaults;
	const auto read = Util::FileHelpers::ReadJsonFile(GetConfigPath(ConfigMode::DEFAULT), defaults, a_error);
	if (read != Util::FileHelpers::JsonFileReadResult::Success) {
		a_error = read == Util::FileHelpers::JsonFileReadResult::NotFound ? "Defaults were not restored because SettingsDefault.json is missing." :
		                                                                    std::format("Defaults could not be read: {}", a_error);
		return false;
	}
	if (!defaults.is_object()) {
		a_error = "Defaults were not restored because SettingsDefault.json must contain an object.";
		return false;
	}
	for (const char* section : { "Menu", "General", "Advanced" }) {
		if (!defaults.contains(section) || !defaults[section].is_object()) {
			a_error = std::format("Defaults were not restored because the {} section is missing or invalid.", section);
			return false;
		}
	}
	// Restoring tuning must not reopen the first-time setup dialog.
	if (globals::menu)
		defaults["Menu"]["FirstTimeSetupCompleted"] = globals::menu->GetSettings().FirstTimeSetupCompleted;
	if (!globals::menu->PrepareSettingsMutation()) {
		a_error = "Could not preserve the saved-settings baseline before restoring defaults.";
		return false;
	}
	SceneSettingsManager::BaseSettingsScope sceneScope;
	json previous;
	try {
		SaveToJson(previous, false);
	} catch (const std::exception& e) {
		a_error = std::format("Could not preserve current settings before restoring defaults: {}", e.what());
		return false;
	}
	bool restored = false;
	try {
		LoadFromJson(defaults);
		const auto automatic = MenuUI::PerformancePage::Apply("Automatic");
		if (!automatic.value("accepted", false))
			throw std::runtime_error(automatic.value("error", "Automatic defaults failed"));
		Presets::LookProfiles::Get().OnDefaultsRestored();
		sceneScope.Finish();
		restored = true;
	} catch (const std::exception& e) {
		a_error = std::format("Defaults could not be applied: {}", e.what());
		try {
			SceneSettingsManager::BaseSettingsScope rollbackScope;
			LoadFromJson(previous);
			rollbackScope.Finish();
			sceneScope.Finish();
		} catch (const std::exception& rollback) {
			a_error += std::format(" Current settings could not be recovered: {}", rollback.what());
		}
		logger::warn("{}", a_error);
	}
	WeatherManager::GetSingleton()->RefreshFeatureOverrides();
	if (globals::menu) {
		globals::menu->RequestSettingsDirtyCheck();
		if (restored)
			globals::menu->ClearSettingsSaveResult();
	}
	return restored;
}

void State::Load(
	ConfigMode a_configMode,
	bool a_allowReload,
	SettingsApplyMode a_applyMode)
{
	MenuUI::PerformancePage::QueueAutomaticDefaults(false);
	SceneSettingsManager::BaseSettingsScope sceneScope;
	Presets::LookProfiles::Get().CaptureFactorySettings();
	json settings = json::object();
	json profileUserSettings = json::object();
	json originalUserSettings;
	bool errorDetected = false;
	auto settingsUserReadResult = Util::FileHelpers::JsonFileReadResult::Error;
	bool presetOverridesApplied = false;

	const auto configPath = GetConfigPath(a_configMode);
	const auto configFolderPath = configPath.parent_path();
	const auto defaultConfigFilePath = GetConfigPath(ConfigMode::DEFAULT);

	try {
		std::filesystem::create_directories(configFolderPath);
	} catch (const std::filesystem::filesystem_error& e) {
		logger::warn("Error creating directory during Load ({}): {}", configFolderPath.string(), e.what());
	}

	auto tryLoadConfig = [](const std::filesystem::path& a_path, json& o_settings) {
		logger::info("Attempting to open config file: {}", a_path.string());

		std::string errorMessage;
		const auto result = Util::FileHelpers::ReadJsonFile(a_path, o_settings, errorMessage);
		if (result == Util::FileHelpers::JsonFileReadResult::Success && !o_settings.is_object()) {
			logger::warn("Config file must contain a JSON object: {}", a_path.string());
			return Util::FileHelpers::JsonFileReadResult::Error;
		}

		if (result == Util::FileHelpers::JsonFileReadResult::Error)
			logger::warn("Unable to read config file {}: {}", a_path.string(), errorMessage);
		return result;
	};

	auto canonicalizeConfig = [](const std::filesystem::path& a_path, const json& a_settings) {
		std::string errorMessage;
		const auto result = SettingsSerialization::CanonicalizeFile(a_path, a_settings, errorMessage);
		if (result == SettingsSerialization::CanonicalizationResult::Rewritten) {
			logger::info("Reordered settings to match the UI: {}", a_path.string());
		} else if (result == SettingsSerialization::CanonicalizationResult::Error) {
			logger::warn("Could not reorder settings file {}: {}", a_path.string(), errorMessage);
		}
		return result;
	};

	auto generateFallbackSettingsInMemory = [&]() {
		settings = json::object();
		std::fill(enabledClasses, enabledClasses + magic_enum::enum_integer(RE::BSShader::Type::Total) - 1, true);
		try {
			SaveToJson(settings, true);
			return true;
		} catch (const std::exception& e) {
			logger::error("Could not generate fallback settings in memory: {}", e.what());
		} catch (...) {
			logger::error("Could not generate fallback settings in memory due to an unknown error");
		}
		return false;
	};

	// LOADING ORDER: Default -> User -> Overrides -> User Overrides (.user files)

	// Step 1: Always start with default settings
	logger::info("Loading default settings from: {}", defaultConfigFilePath.string());
	const auto defaultResult = tryLoadConfig(defaultConfigFilePath, settings);
	bool loadedDefaultFromDisk = defaultResult == Util::FileHelpers::JsonFileReadResult::Success;
	if (defaultResult == Util::FileHelpers::JsonFileReadResult::NotFound) {
		logger::info("No usable default config ({}), generating a new one", defaultConfigFilePath.string());
		std::fill(enabledClasses, enabledClasses + magic_enum::enum_integer(RE::BSShader::Type::Total) - 1, true);
		Save(ConfigMode::DEFAULT);
		loadedDefaultFromDisk =
			tryLoadConfig(defaultConfigFilePath, settings) == Util::FileHelpers::JsonFileReadResult::Success;
		if (!loadedDefaultFromDisk) {
			logger::warn("Could not persist default settings; continuing with an in-memory baseline");
			if (!generateFallbackSettingsInMemory())
				return;
		}
	} else if (defaultResult == Util::FileHelpers::JsonFileReadResult::Error) {
		logger::error("Default config is invalid or unreadable; preserving it and using an in-memory baseline: {}", defaultConfigFilePath.string());
		if (!generateFallbackSettingsInMemory())
			return;
	}
	if (loadedDefaultFromDisk) {
		canonicalizeConfig(defaultConfigFilePath, settings);
		SettingsMigrations::MigrateEditorSettingsRootLayer(settings);
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(settings);
		if (auto adaptiveIt = settings.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
			adaptiveIt != settings.end())
			SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(*adaptiveIt);
	}

	Presets::LookProfiles::Get().LoadModlistDefaults(settings);
	const auto profileDefaults = settings;
	// Step 2: Apply user settings on top of defaults.
	if (a_configMode == ConfigMode::USER) {
		json userSettings;
		settingsUserReadResult = tryLoadConfig(configPath, userSettings);
		if (settingsUserReadResult == Util::FileHelpers::JsonFileReadResult::Success) {
			originalUserSettings = userSettings;
			auto presetCompatibility = PresetCompatibility::Evaluate(userSettings, Plugin::VERSION_LABEL);
			PresetCompatibility::Publish(presetCompatibility);
			if (!presetCompatibility.ShouldApply()) {
				logger::error(
					"Rejected user settings without modifying {}: {}",
					configPath.string(),
					presetCompatibility.message);
			} else {
				if (presetCompatibility.disposition == PresetCompatibility::Disposition::kCompatible)
					logger::info("Accepted marked preset: {}", presetCompatibility.message);
				const auto adaptiveBalanceIt = userSettings.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
				const bool userDefinedAdaptiveBalance =
					(adaptiveBalanceIt != userSettings.end() && adaptiveBalanceIt->is_object()) ||
					std::ranges::any_of(SettingsMigrations::kLegacyAppearanceSettingsNames, [&](std::string_view name) {
						const auto legacy = userSettings.find(name.data());
						return legacy != userSettings.end() && legacy->is_object();
					});
				std::string conversionError;
				if (!SettingsMigrations::PrepareUserSettingsLayer(userSettings, conversionError)) {
					presetCompatibility.disposition = PresetCompatibility::Disposition::kRejected;
					presetCompatibility.message = "Settings conversion failed: " + conversionError;
					PresetCompatibility::Publish(presetCompatibility);
					logger::error("Rejected user settings without modifying {}: {}", configPath.string(), presetCompatibility.message);
				} else {
					if (!PresetCompatibility::NeedsUserMigration(originalUserSettings))
						canonicalizeConfig(configPath, originalUserSettings);
					if (const auto sourceAdaptiveIt = userSettings.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
						sourceAdaptiveIt != userSettings.end() && SettingsMigrations::HasForcedLegacyWaterAppearance(*sourceAdaptiveIt)) {
						if (auto targetAdaptiveIt = settings.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
							targetAdaptiveIt != settings.end())
							SettingsMigrations::ClearExplicitAdaptiveBalanceWaterProfiles(*targetAdaptiveIt);
					}
					if (auto adaptiveIt = userSettings.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data());
						adaptiveIt != userSettings.end())
						SettingsMigrations::MarkExplicitAdaptiveBalanceWaterProfiles(*adaptiveIt);
					profileUserSettings = userSettings;
					for (const auto& [key, value] : userSettings.items()) {
						if (Util::Settings::OverlayCoreSettings(settings, key, value))
							continue;
						auto existingIt = settings.find(key);
						if (Presets::LookProfiles::Get().HasModlistDefaults() && existingIt != settings.end() &&
							existingIt->is_object() && value.is_object() &&
							Presets::ModlistSettings::OwnsSection(key)) {
							Presets::Overlay(*existingIt, value);
							continue;
						}
						if (!userDefinedAdaptiveBalance &&
							key == SettingsMigrations::kAdaptiveBalanceSettingsName &&
							existingIt != settings.end() && existingIt->is_object() && value.is_object()) {
							// Legacy utility-only sources produce a partial visual patch;
							// overlay it to retain richer defaults from Settings.json.
							existingIt->merge_patch(value);
						} else {
							settings[key] = value;
						}
					}
					logger::info("Applied user settings from: {}", configPath.string());
				}
			}
		} else if (settingsUserReadResult == Util::FileHelpers::JsonFileReadResult::NotFound) {
			PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
			logger::info("No user config file found at: {}", configPath.string());
		} else {
			PresetCompatibility::Evaluation evaluation;
			evaluation.disposition = PresetCompatibility::Disposition::kRejected;
			evaluation.currentVersion = std::string{ Plugin::VERSION_LABEL };
			evaluation.message = "SettingsUser.json is unreadable; defaults remain active and the source file is protected from overwrite.";
			PresetCompatibility::Publish(std::move(evaluation));
		}
	}

	// Retire legacy distances before a separate-field override can merge with them.
	try {
		if (auto lighting = settings.find("Light Limit Fix"); lighting != settings.end())
			LightLimitFixDetail::ShadowCulling::MigrateLegacyOverride(*lighting);
	} catch (const std::exception& error) {
		logger::warn("Shadow-culling migration deferred to feature validation: {}", error.what());
	}

	// Step 3: Discover and prepare overrides (applied after user settings, so overrides take priority)
	auto overrideManager = SettingsOverrideManager::GetSingleton();
	size_t overridesDiscovered = overrideManager->DiscoverOverrides();

	// Cleanup stale user override files (where override hash has changed)
	if (overridesDiscovered > 0) {
		logger::info("Discovered {} override files", overridesDiscovered);
		overrideManager->CleanupStaleUserOverrides();

		// Apply global overrides to main settings
		size_t globalOverrides = overrideManager->ApplyGlobalOverrides(settings);
		if (globalOverrides > 0) {
			presetOverridesApplied = true;
			logger::info("Applied {} global override(s)", globalOverrides);
		}

		// Apply global user overrides on top (if any)
		if (overrideManager->LoadUserOverride("Global", settings)) {
			presetOverridesApplied = true;
			logger::info("Applied global user override customizations");
		}
	}
	SettingsMigrations::MigrateAdaptiveBalanceRootLayer(settings);

	try {
		if (const auto presets = profileUserSettings.find("Presets"); presets != profileUserSettings.end() &&
																	  presets->is_object() && presets->contains("csxLookSchema") && (*presets)["csxLookSchema"] == 1) {
			// Managed settings retain legacy author baselines, but personal edits are the final layer.
			for (const char* section : { "Menu", "Advanced", "General", "Disable at Boot", "Replace Original Shaders" })
				if (profileUserSettings.contains(section))
					Presets::Overlay(settings[section], profileUserSettings[section]);
		}
		// Load core settings (Menu, Advanced, General, Replace Original Shaders)
		logger::info("Loading core settings");
		LoadFromJson(settings, false, a_applyMode);
		// Ensure 'Disable at Boot' section exists in the JSON
		if (!settings.contains("Disable at Boot") || !settings["Disable at Boot"].is_object()) {
			// Initialize to an empty object if it doesn't exist
			settings["Disable at Boot"] = json::object();
		}

		json& disabledFeaturesJson = settings["Disable at Boot"];
		ApplyDefaultDisableAtBootSettings(disabledFeaturesJson);
		ApplyForcedDisableAtBootSettings(disabledFeaturesJson);
		logger::info("Loading 'Disable at Boot' settings");

		disabledFeatures.clear();
		for (auto& [featureName, featureStatus] : disabledFeaturesJson.items()) {
			if (featureStatus.is_boolean()) {
				disabledFeatures[featureName] = featureStatus.get<bool>();
			} else {
				logger::warn("Invalid entry for feature '{}' in 'Disable at Boot', expected boolean.", featureName);
			}
		}
		for (auto* feature : Feature::GetFeatureList()) {
			try {
				const std::string featureName = feature->GetShortName();
				bool isDisabled = disabledFeatures.contains(featureName) && disabledFeatures[featureName];
				if (!isDisabled) {
					logger::info("Loading Feature: '{}'", featureName);

					// Load base feature settings from the merged default and user config.
					feature->Load(settings);
					if (!feature->loaded) {
						logger::info("Feature '{}' did not finish loading; skipping post-load initialization.", featureName);
						continue;
					}

					// Register weather variables (features opt-in by implementing this)
					feature->RegisterWeatherVariables();

					// Apply feature-specific overrides on top (overrides take priority over user settings)
					if (overrideManager->HasFeatureOverrides(featureName) ||
						(featureName == SettingsMigrations::kAdaptiveBalanceFeatureName && overrideManager->HasUserOverride(featureName))) {
						json featureJson;
						feature->SaveSettings(featureJson);  // Get current settings as JSON

						// Apply overrides
						size_t appliedOverrides = overrideManager->ApplyOverrides(featureName, featureJson);
						if (appliedOverrides > 0) {
							presetOverridesApplied = true;
							logger::info("Applied {} override(s) to {}", appliedOverrides, feature->GetName());
						}

						// Apply user override customizations on top (if any)
						if (!profileUserSettings.value("Presets", json::object()).contains("csxLookSchema") &&
							overrideManager->LoadUserOverride(featureName, featureJson)) {
							presetOverridesApplied = true;
							logger::info("Applied user override customizations to {}", feature->GetName());
						}

						// Reload settings with overrides applied
						try {
							feature->LoadSettings(featureJson);
						} catch (...) {
							logger::warn("Invalid override settings for {}, keeping original settings.", feature->GetName());
						}
					}

					if (profileUserSettings.value("Presets", json::object()).contains("csxLookSchema")) {
						if (const auto user = profileUserSettings.find(feature->GetName()); user != profileUserSettings.end() && user->is_object()) {
							json values;
							feature->SaveSettings(values);
							OverlayManagedFeatureSettings(values, *user, featureName);
							feature->LoadSettings(values);
						}
					}

					// Capture current values as user settings baseline for weather overrides
					WeatherVariables::GlobalWeatherRegistry::GetSingleton()->CaptureFeatureUserSettings(featureName);
				} else {
					logger::info("Feature '{}' is disabled at boot.", featureName);
				}
			} catch (const std::exception& e) {
				const auto displayName = feature->GetDisplayName();
				feature->failedLoadedMessage = feature->failedLoadedMessage.empty() ?
				                                   (displayName + " failed to load. Check CSX.log") :
				                                   (feature->failedLoadedMessage + "\n" + displayName + " failed to load. Check CSX.log");
				logger::warn("Error loading setting for feature '{}': {}", feature->GetShortName(), e.what());
			}
		}

		WeatherManager::GetSingleton()->NotifyUserSettingsChanged();

		Presets::LookProfiles::Get().Load(profileDefaults, profileUserSettings);
		if (originalUserSettings.is_object() && PresetCompatibility::GetPublished().ShouldApply() &&
			!Presets::LookProfiles::Get().IsManaged()) {
			auto savedBaseline = originalUserSettings;
			SaveToJson(savedBaseline, false);
			Presets::LookProfiles::Get().StageLegacySettings(originalUserSettings, savedBaseline);
		}
		const auto currentVersion = std::string{ Plugin::VERSION_LABEL };
		const auto versionIt = settings.find("Version");
		if (versionIt == settings.end() || !versionIt->is_string() || versionIt->get<std::string>() != currentVersion) {
			const auto loadedVersion = versionIt != settings.end() && versionIt->is_string() ?
			                               versionIt->get<std::string>() :
			                               std::string{ "<missing or invalid>" };
			logger::info("Loaded config for version {}; version {} will be written on save", loadedVersion, currentVersion);
		}

		FeatureIssues::ScanForOrphanedFeatureINIs();

		// The game-facing path includes the winning MO2 provider, regardless of its physical mod folder.
		if (a_applyMode == SettingsApplyMode::StartupHydration && a_configMode == ConfigMode::USER) {
			const bool missingSettingsUser = settingsUserReadResult == Util::FileHelpers::JsonFileReadResult::NotFound;
			const auto& profiles = Presets::LookProfiles::Get();
			const bool sourceLoadFailed = defaultResult == Util::FileHelpers::JsonFileReadResult::Error || overrideManager->HasDiscoveryFailed() ||
			                              !profiles.GetModlistError().empty() || !profiles.GetLoadError().empty() || !PresetCompatibility::GetPublished().ShouldApply();
			const bool preferencesOnly = profiles.HasModlistDefaults() && Presets::ModlistSettings::HasOnlyPreferences(originalUserSettings);
			const bool applyDefaults = (missingSettingsUser || preferencesOnly) && !sourceLoadFailed && !presetOverridesApplied;
			MenuUI::PerformancePage::QueueAutomaticDefaults(applyDefaults);
			logger::info("Automatic startup defaults {}: SettingsUser path='{}', confirmed missing={}, source load failed={}, preset overrides applied={}",
				applyDefaults ? "queued" : "skipped", configPath.string(), missingSettingsUser, sourceLoadFailed, presetOverridesApplied);
		}
		logger::info("Loading Settings Complete");
	} catch (const json::exception& e) {
		logger::warn("General JSON error accessing settings: {}; preserving the source config", e.what());
		errorDetected = true;
	} catch (const std::exception& e) {
		logger::warn("General error accessing settings: {}; preserving the source config", e.what());
		errorDetected = true;
	}
	if (errorDetected && a_allowReload && a_configMode != ConfigMode::DEFAULT) {
		logger::warn("Loading default settings after the selected config failed");
		Load(ConfigMode::DEFAULT, false, a_applyMode);
	}
	if (!errorDetected && globals::menu)
		globals::menu->ResetSettingsDirtyState();
}

void State::SaveToJson(
	nlohmann::json& settings,
	bool a_includeMissingUnloadedFeatures)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	Presets::Overlay(settings, appliedPresetSettings);
	Presets::LookProfiles::Get().SaveSelection(settings);
	SettingsMigrations::MigrateAdaptiveBalanceRootLayer(settings);
	const auto shaderCache = globals::shaderCache;

	globals::menu->Save(settings["Menu"]);
	MenuUI::PerformancePage::Save(settings);

	json advanced;
	advanced["Dump Shaders"] = shaderCache->IsDump();
	advanced["Log Level"] = logLevel;
	advanced["Shader Defines"] = GetShaderDefinesSnapshot()->authoredText;
	const auto threadLimits = shaderCache->GetCompilationThreadLimits();
	advanced["Compiler Threads"] = threadLimits.first;
	advanced["Background Compiler Threads"] = threadLimits.second;
	advanced["Use FileWatcher"] = shaderCache->UseFileWatcher();
	advanced["Frame Annotations"] = frameAnnotations;
#ifdef TRACY_SUPPORT
	advanced["Tracy Per-Draw Zones"] = Util::TracyZones::PerDrawZonesEnabled();
#endif
	advanced["Refraction Scale"] = refractionScale;
	advanced["PBR Metal Reflection Scale"] = pbrMetalReflectionScale;
	advanced["PBR Metal Highlight Scale"] = pbrMetalHighlightScale;
	advanced["PBR Verbose JSON Logging"] = globals::features::truePBR.enableVerboseJsonLogging;
	advanced["Partial Precision"] = enablePartialPrecision.load(std::memory_order_relaxed);
	settings["Advanced"] = advanced;

	json general;
	general["Enable Shaders"] = shaderCache->IsEnableRequested();
	general["Enable Disk Cache"] = shaderCache->IsDiskCache();
	general["Skip Unchanged Shaders"] = shaderCache->IsSkipUnchangedShaders();
	general["Enable Async"] = shaderCache->IsAsync();

	settings["General"] = general;

	json originalShaders;
	ForEachShaderTypeWithIndex([&](auto type, int classIndex) {
		originalShaders[magic_enum::enum_name(type)] = enabledClasses[classIndex];
	});
	settings["Replace Original Shaders"] = originalShaders;

	json disabledFeaturesJson;
	for (const auto& [featureName, isDisabled] : disabledFeatures) {
		if (IsForcedDisableAtBootFeature(featureName))
			continue;

		disabledFeaturesJson[featureName] = isDisabled;
	}
	ApplyDefaultDisableAtBootSettings(disabledFeaturesJson);
	settings["Disable at Boot"] = disabledFeaturesJson;

	settings["Version"] = std::string{ Plugin::VERSION_LABEL };

	// Save feature settings.
	for (auto* feature : Feature::GetFeatureList()) {
		// Preserve the last valid settings for features which were disabled, missing,
		// or incompatible and therefore never loaded into memory.
		const std::string settingsName = feature->GetName();
		if (feature->loaded || (a_includeMissingUnloadedFeatures && !settings.contains(settingsName))) {
			if (feature->loaded) {
				if (feature->HasFeatureSettings())
					feature->SaveBaseSettings(settings[settingsName]);
			} else {
				feature->Save(settings);
			}
		}
	}
}

void State::LoadFromJson(
	nlohmann::json& settings,
	bool a_loadFeatureSettings,
	SettingsApplyMode a_applyMode)
{
	PerformanceTuningRenderer::NotifyConfigurationChanging();
	std::lock_guard<std::mutex> lock(m_mutex);
	appliedPresetSettings = json::object();
	SettingsMigrations::MigrateReverseZStartup(settings);
	SettingsMigrations::MigrateEditorSettingsRootLayer(settings);
	if (a_loadFeatureSettings)
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(settings);
	const auto shaderCache = globals::shaderCache;

	MenuUI::PerformancePage::Load(settings);

	// Load Menu settings
	if (settings.contains("Menu") && settings["Menu"].is_object()) {
		globals::menu->Load(settings["Menu"]);
	}

	globals::features::truePBR.enableVerboseJsonLogging = false;
#ifdef TRACY_SUPPORT
	Util::TracyZones::SetPerDrawZones(false);
#endif
	if (settings.contains("Advanced") && settings["Advanced"].is_object()) {
		json& advanced = settings["Advanced"];
		if (advanced.contains("Dump Shaders") && advanced["Dump Shaders"].is_boolean())
			shaderCache->SetDump(advanced["Dump Shaders"]);
		if (advanced.contains("Log Level") && advanced["Log Level"].is_number_integer()) {
			SetLogLevel(
				magic_enum::enum_cast<spdlog::level::level_enum>(advanced["Log Level"].get<int>())
					.value_or(spdlog::level::info));
		}
		if (advanced.contains("Shader Defines") && advanced["Shader Defines"].is_string())
			SetDefines(advanced["Shader Defines"]);
		auto threadLimits = shaderCache->GetCompilationThreadLimits();
		if (advanced.contains("Compiler Threads") && advanced["Compiler Threads"].is_number_integer())
			threadLimits.first = advanced["Compiler Threads"].get<int32_t>();
		if (advanced.contains("Background Compiler Threads") && advanced["Background Compiler Threads"].is_number_integer())
			threadLimits.second = advanced["Background Compiler Threads"].get<int32_t>();
		shaderCache->SetCompilationThreadLimits(threadLimits.first, threadLimits.second);
		if (advanced.contains("Use FileWatcher") && advanced["Use FileWatcher"].is_boolean())
			shaderCache->SetFileWatcher(advanced["Use FileWatcher"]);
		if (advanced.contains("Frame Annotations") && advanced["Frame Annotations"].is_boolean()) {
			frameAnnotations = advanced["Frame Annotations"];
			useFrameAnnotations = frameAnnotations;
		}
#ifdef TRACY_SUPPORT
		if (advanced.contains("Tracy Per-Draw Zones") && advanced["Tracy Per-Draw Zones"].is_boolean())
			Util::TracyZones::SetPerDrawZones(advanced["Tracy Per-Draw Zones"].get<bool>());
#endif
		if (advanced.contains("Refraction Scale") && advanced["Refraction Scale"].is_number())
			refractionScale = std::clamp(advanced["Refraction Scale"].get<float>(), 0.0f, 2.0f);
		if (advanced.contains("PBR Metal Reflection Scale") && advanced["PBR Metal Reflection Scale"].is_number())
			pbrMetalReflectionScale = std::clamp(advanced["PBR Metal Reflection Scale"].get<float>(), 0.0f, 2.0f);
		if (advanced.contains("PBR Metal Highlight Scale") && advanced["PBR Metal Highlight Scale"].is_number())
			pbrMetalHighlightScale = std::clamp(advanced["PBR Metal Highlight Scale"].get<float>(), 0.0f, 2.0f);
		if (advanced.contains("PBR Verbose JSON Logging") && advanced["PBR Verbose JSON Logging"].is_boolean())
			globals::features::truePBR.enableVerboseJsonLogging = advanced["PBR Verbose JSON Logging"].get<bool>();
		if (advanced.contains("Partial Precision") && advanced["Partial Precision"].is_boolean())
			enablePartialPrecision.store(advanced["Partial Precision"].get<bool>(), std::memory_order_relaxed);
	}

	if (settings.contains("General") && settings["General"].is_object()) {
		json& general = settings["General"];
		if (general.contains("Enable Shaders") && general["Enable Shaders"].is_boolean()) {
			const bool enableShaders = general["Enable Shaders"];
			if (a_applyMode == SettingsApplyMode::StartupHydration)
				shaderCache->RestoreEnabledSetting(enableShaders);
			else
				shaderCache->SetEnabled(enableShaders);
		}
		if (general.contains("Enable Disk Cache") && general["Enable Disk Cache"].is_boolean())
			shaderCache->SetDiskCache(general["Enable Disk Cache"]);
		if (general.contains("Skip Unchanged Shaders") && general["Skip Unchanged Shaders"].is_boolean())
			shaderCache->SetSkipUnchangedShaders(general["Skip Unchanged Shaders"]);
		if (general.contains("Enable Async") && general["Enable Async"].is_boolean())
			shaderCache->SetAsync(general["Enable Async"]);
	}

	if (settings.contains("Replace Original Shaders") && settings["Replace Original Shaders"].is_object()) {
		json& originalShaders = settings["Replace Original Shaders"];
		ForEachShaderTypeWithIndex([&](auto type, int classIndex) {
			auto name = magic_enum::enum_name(type);
			if (originalShaders.contains(name) && originalShaders[name].is_boolean()) {
				enabledClasses[classIndex] = originalShaders[name];
			} else {
				logger::warn("Invalid entry for shader class '{}', using current value", name);
			}
		});
	}

	if (a_loadFeatureSettings) {
		// Load feature settings (only for already-loaded features).
		auto* weatherRegistry =
			WeatherVariables::GlobalWeatherRegistry::GetSingleton();
		for (auto* feature : Feature::GetFeatureList()) {
			if (feature->loaded) {
				feature->Load(settings);
				if (feature->loaded) {
					weatherRegistry->CaptureFeatureUserSettings(
						feature->GetShortName());
				}
			}
		}
		WeatherManager::GetSingleton()->NotifyUserSettingsChanged();
	}
}

bool State::SaveFirstTimeSetupSettings(const json& a_values, std::string& a_error)
{
	a_error.clear();
	try {
		const auto isBinding = [](const json& binding) {
			const auto isKey = [](const json& key) {
				return key.is_number_integer() && key >= 0 && key <= (std::numeric_limits<uint32_t>::max)();
			};
			return isKey(binding) || (binding.is_array() && binding.size() <= 4 && std::all_of(binding.begin(), binding.end(), isKey));
		};
		if (!a_values.is_object() || a_values.size() != 3 ||
			!a_values.contains("FirstTimeSetupCompleted") || a_values.at("FirstTimeSetupCompleted") != true ||
			!a_values.contains("ToggleKey") || !isBinding(a_values.at("ToggleKey")) ||
			!a_values.contains("CSEditorToggleKey") || !isBinding(a_values.at("CSEditorToggleKey"))) {
			a_error = "The setup settings are incomplete.";
			return false;
		}
		return SaveSettingsPatch(json{ { "Menu", a_values } }, a_error);
	} catch (const std::exception& error) {
		a_error = error.what();
	} catch (...) {
		a_error = "An unknown error prevented saving setup settings.";
	}
	return false;
}

bool State::SaveUIPreferences(const json& a_values, std::string& a_error)
{
	a_error.clear();
	if (!UIPreferences::Valid(a_values)) {
		a_error = "The UI preference patch contains unsupported fields or values.";
		return false;
	}
	if (Util::IsSettingsSaveBlocked(this) || PerformanceTuningRenderer::BlocksSettingsInteraction()) {
		a_error = "UI preferences cannot be saved while settings are owned by another operation.";
		return false;
	}
	return SaveSettingsPatch(a_values, a_error);
}

bool State::SaveSettingsPatch(const json& a_patch, std::string& a_error)
{
	std::unique_lock persistenceLock(settingsPersistenceMutex, std::try_to_lock);
	if (!persistenceLock.owns_lock()) {
		a_error = "Settings are being initialized or saved. Try again when it finishes.";
		return false;
	}
	try {
		const auto compatibility = PresetCompatibility::GetPublished();
		if (!compatibility.ShouldApply()) {
			a_error = compatibility.message;
			return false;
		}
		const auto configPath = GetConfigPath(ConfigMode::USER);
		json saved = json::object();
		if (Util::FileHelpers::ReadJsonFile(configPath, saved, a_error) == Util::FileHelpers::JsonFileReadResult::Error)
			return false;
		if (!PresetCompatibility::PrepareUserSave(saved, Plugin::VERSION_LABEL, false, a_error))
			return false;
		const auto previous = saved;
		bool changed = false;
		for (const auto& [section, values] : a_patch.items()) {
			if (saved.contains(section) && !saved.at(section).is_object()) {
				a_error = "The saved " + section + " settings are not a JSON object.";
				return false;
			}
			auto& target = saved[section];
			for (const auto& [key, value] : values.items()) {
				if (!target.contains(key) || target.at(key) != value) {
					target[key] = value;
					changed = true;
				}
			}
		}
		if (!changed)
			return true;
		if (!SettingsSerialization::WriteFileAtomic(configPath, saved, a_error))
			return false;
		Presets::LookProfiles::Get().AcceptLegacySettingsPatch(previous, saved);
		return true;
	} catch (const std::exception& error) {
		a_error = error.what();
	} catch (...) {
		a_error = "An unknown error prevented saving settings.";
	}
	return false;
}

bool State::Save(ConfigMode a_configMode, Feature* a_feature)
{
	const auto configPath = GetConfigPath(a_configMode);
	const auto configName = configPath.filename().string();
	const auto reportFailure = [&](std::string a_logMessage, std::string a_userMessage) {
		logger::warn("{}", a_logMessage);
		if (a_configMode == ConfigMode::USER && globals::menu)
			globals::menu->ReportSettingsSaveResult(false, std::move(a_userMessage));
		return false;
	};
	std::unique_lock persistenceLock(settingsPersistenceMutex, std::try_to_lock);
	if (!persistenceLock.owns_lock())
		return reportFailure("Settings persistence is busy", "Settings are being initialized or saved. Try again when it finishes.");
	if (a_configMode == ConfigMode::USER && (Util::IsSettingsSaveBlocked(this) || PerformanceTuningRenderer::BlocksSettingsInteraction()))
		return reportFailure("Settings save is unavailable while settings are busy", "Settings could not be saved during initialization, a game save/load or a performance comparison. Try again when it finishes.");
	if (a_feature && (a_configMode != ConfigMode::USER || !a_feature->loaded || !a_feature->HasFeatureSettings() || !globals::menu->PrepareSettingsMutation()))
		return reportFailure("Feature settings save is unavailable", "Feature settings could not be saved while unavailable or busy.");
	if (a_configMode == ConfigMode::USER) {
		const auto compatibility = PresetCompatibility::GetPublished();
		if (!compatibility.ShouldApply()) {
			return reportFailure(
				std::format("Refusing to overwrite rejected user settings: {}", compatibility.message),
				std::format(
					"Settings were not saved because SettingsUser.json was rejected: {} Replace or remove that file, then reload CSX.",
					compatibility.message));
		}
	}
	json settings = json::object();

	// Seed every save with its existing JSON so settings belonging to an unavailable
	// feature and unknown forward-compatible top-level sections survive, including in defaults.
	std::string readError;
	json existingSettings;
	const auto readResult = Util::FileHelpers::ReadJsonFile(configPath, existingSettings, readError);
	if (readResult == Util::FileHelpers::JsonFileReadResult::Success) {
		if (existingSettings.is_object()) {
			settings = existingSettings;
		} else {
			return reportFailure(
				std::format("Refusing to overwrite config which is not a JSON object: {}", configPath.string()),
				std::format(
					"Settings were not saved because the existing {} is not a JSON object. Fix or remove that file, then try again.",
					configName));
		}
	} else if (readResult == Util::FileHelpers::JsonFileReadResult::Error) {
		return reportFailure(
			std::format("Refusing to overwrite unreadable config {}: {}", configPath.string(), readError),
			std::format("Settings were not saved because {} could not be read: {}", configName, readError));
	}

	try {
		if (a_configMode == ConfigMode::USER &&
			!PresetCompatibility::PrepareUserSave(settings, Plugin::VERSION_LABEL, false, readError))
			return reportFailure(readError, "Settings were not saved: " + readError);
		json upgradedPerformance;
		if (a_configMode == ConfigMode::USER && settings.contains("Performance Profiles") && settings["Performance Profiles"]["version"] == 1) {
			PerformanceProfiles::UserProfile savedPerformance;
			if (!savedPerformance.Load(settings.at("Performance Profiles")))
				throw std::invalid_argument("The saved performance profile format is invalid or unsupported.");
			upgradedPerformance = savedPerformance.Save();
		}
		if (a_configMode == ConfigMode::USER && !Presets::LookProfiles::Get().PrepareLegacySave(settings, readError))
			return reportFailure(readError, readError);
		SettingsMigrations::MigrateEditorSettingsRootLayer(settings);
		SettingsMigrations::MigrateAdaptiveBalanceRootLayer(settings);
		if (upgradedPerformance.is_object() && settings.at("Performance Profiles").value("version", json{}) == 1)
			settings["Performance Profiles"] = std::move(upgradedPerformance);
		if (a_feature) {
			if (FeatureSettingsScope::Includes(a_feature->GetName(), FeatureSettingsScope::kReverseZ))
				SettingsMigrations::MigrateReverseZStartup(settings);
			json featureSettings = json::object();
			FeatureSettingsScope::Copy(featureSettings, settings, a_feature->GetName());
			for (auto* feature : Feature::GetFeatureList())
				if (feature->loaded && FeatureSettingsScope::Includes(a_feature->GetName(), feature->GetName()))
					feature->SaveBaseSettings(featureSettings[feature->GetName()]);
			globals::menu->CaptureFeatureMenuSettings(a_feature->GetName(), featureSettings);
			FeatureSettingsScope::Copy(settings, featureSettings, a_feature->GetName());
		} else {
			SaveToJson(settings, a_configMode == ConfigMode::DEFAULT);
		}
		for (auto* feature : Feature::GetFeatureList())
			if (feature->loaded && feature->HasFeatureSettings() && (!a_feature || FeatureSettingsScope::Includes(a_feature->GetName(), feature->GetName())))
				feature->ValidateSettingsForSave(settings.at(feature->GetName()));
	} catch (const std::exception& e) {
		return reportFailure(
			std::format("Failed to collect settings for {}: {}", configPath.string(), e.what()),
			std::format("Settings were not saved because the active values could not be collected: {}", e.what()));
	} catch (...) {
		return reportFailure(
			std::format("Failed to collect settings for {} due to an unknown error", configPath.string()),
			"Settings were not saved because the active values could not be collected. See CSX.log.");
	}

	std::string writeError;
	try {
		if (a_configMode == ConfigMode::USER &&
			!PresetCompatibility::PrepareUserSave(settings, Plugin::VERSION_LABEL, true, writeError))
			return reportFailure(writeError, "Settings were not saved: " + writeError);
		if (a_configMode == ConfigMode::USER && !Presets::LookProfiles::Get().PrepareSave(settings, writeError, a_feature))
			return reportFailure(writeError, writeError);
	} catch (const std::exception& error) {
		return reportFailure(error.what(), "Settings were not saved because the Visuals profile could not be collected.");
	}
	const bool migrating = a_configMode == ConfigMode::USER && readResult == Util::FileHelpers::JsonFileReadResult::Success &&
	                       PresetCompatibility::NeedsUserMigration(existingSettings);
	const bool written = migrating ? SettingsSerialization::WriteMigratedFileAtomic(configPath, existingSettings, settings, writeError) :
	                                 SettingsSerialization::WriteFileAtomic(configPath, settings, writeError);
	if (!written) {
		return reportFailure(
			std::format("Failed to save settings to {}: {}", configPath.string(), writeError),
			std::format("Settings were not saved to {}: {}", configName, writeError));
	}

	if (a_configMode == ConfigMode::USER) {
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(settings, Plugin::VERSION_LABEL));
		const bool adoptingProfile = !Presets::LookProfiles::Get().IsManaged();
		if (!Presets::LookProfiles::Get().AcceptSavedSettings(settings, writeError))
			return reportFailure(writeError, "Settings were written, but their profile metadata could not be adopted. Reload settings: " + writeError);
		if (adoptingProfile && globals::menu)
			globals::menu->AcceptSavedProfileMetadata(settings);
		std::vector<std::string> postSaveFailures;
		for (auto* feature : Feature::GetFeatureList()) {
			if (!feature->loaded || (a_feature && !FeatureSettingsScope::Includes(a_feature->GetName(), feature->GetName())))
				continue;
			try {
				feature->OnSettingsSaved();
			} catch (const std::exception& e) {
				logger::warn("Post-save handling failed for {}: {}", feature->GetName(), e.what());
				postSaveFailures.push_back(feature->GetDisplayName());
			} catch (...) {
				logger::warn("Post-save handling failed for {} due to an unknown error", feature->GetName());
				postSaveFailures.push_back(feature->GetDisplayName());
			}
		}

		const auto overrideFailures = SaveUserOverrides(settings, a_feature);
		if (!postSaveFailures.empty() || !overrideFailures.empty()) {
			std::string failureDetails;
			if (!overrideFailures.empty())
				failureDetails = std::format("override customizations for {}", JoinSettingLayerNames(overrideFailures));
			if (!postSaveFailures.empty()) {
				if (!failureDetails.empty())
					failureDetails += "; ";
				failureDetails += std::format("post-save handling for {}", JoinSettingLayerNames(postSaveFailures));
			}

			return reportFailure(
				std::format(
					"Settings save incomplete after writing {}: failed {}",
					configPath.string(), failureDetails),
				std::format(
					"{} was written, but {} could not be persisted. Changes remain marked unsaved; see CSX.log.",
					configName, failureDetails));
		}

		Presets::LookProfiles::Get().OnSettingsSaved(a_feature);
		if (globals::menu) {
			if (a_feature)
				globals::menu->AcceptCurrentFeatureSettingsAsClean(a_feature->GetName());
			else
				globals::menu->ResetSettingsDirtyState();
			globals::menu->ReportSettingsSaveResult(
				true,
				a_feature ? std::format("{} settings saved successfully to {}.", a_feature->GetDisplayName(), configName) :
							std::format("Settings saved successfully to {}.", configName));
		}
	}

	logger::info("Saved settings to {}", configPath.string());
	return true;
}

bool State::ValidateCache(CSimpleIniA& a_ini)
{
	bool valid = true;
	for (auto* feature : Feature::GetFeatureList())
		valid = valid && feature->ValidateCache(a_ini);
	return valid;
}

void State::WriteDiskCacheInfo(CSimpleIniA& a_ini)
{
	for (auto* feature : Feature::GetFeatureList())
		feature->WriteDiskCacheInfo(a_ini);
}

void State::SetLogLevel(spdlog::level::level_enum a_level)
{
	if (globals::game::isVR && a_level > spdlog::level::debug)
		Upscaling::DisableVRMenuPresentationTraceDiagnostics();

	logLevel = a_level;
	spdlog::set_level(logLevel);
	// Debug menu tracing can emit thousands of records per frame. Keep those
	// records enabled, but do not turn every Debug/Trace write into a synchronous
	// disk flush. Info and higher still flush promptly, while the trace session
	// boundaries explicitly flush their buffered diagnostic tail.
	const auto flushLevel = std::max(logLevel, spdlog::level::info);
	spdlog::flush_on(flushLevel);
	logger::info("Log Level set to {} ({})", magic_enum::enum_name(logLevel), magic_enum::enum_integer(logLevel));

#ifdef DEVBENCH_BRIDGE_ENABLED
	// Testers can enable debug logging after the D3D device was initialized.
	// Install the otherwise dormant trace hooks at that point as well.
	if (globals::game::isVR && IsDeveloperMode() && globals::d3d::context)
		Upscaling::InstallVRMenuPresentationTraceD3DHooks(globals::d3d::context);
#endif
}

spdlog::level::level_enum State::GetLogLevel()
{
	return logLevel;
}

void State::SetDefines(std::string a_defines)
{
	ShaderDefinesSnapshot snapshot;
	auto defines = pystring::split(a_defines, ";");
	for (const auto& define : defines) {
		auto cleanedDefine = pystring::strip(define);
		auto token = pystring::split(cleanedDefine, "=");
		if (token.empty() || token[0].empty())
			continue;
		if (token.size() > 2) {
			logger::warn("Define string has too many '='; ignoring {}", define);
			continue;
		}
		auto name = pystring::strip(token[0]);
		if (name == "REVERSE_Z" || name.starts_with("CSX_DEPTH_ORDER_TEST_") || name == "CSX_PERF_REFERENCE_FLAGS") {
			logger::warn("Depth convention defines are renderer-owned; ignoring {}", name);
			continue;
		}
		std::string definition;
		if (token.size() == 2) {
			definition = pystring::strip(token[1]);
		}
		if (!snapshot.canonicalText.empty())
			snapshot.canonicalText += ";";
		// Preserve the accepted user text exactly as before (apart from the
		// existing outer whitespace trim). The parsed pair remains normalized
		// for D3D macro ownership, while cache suffixes and saved settings do not
		// change merely because snapshotting became thread-safe.
		snapshot.canonicalText += cleanedDefine;
		snapshot.defines.emplace_back(std::move(name), std::move(definition));
	}

	snapshot.authoredText = snapshot.canonicalText;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (const auto reference = CSX::Diagnostics::PerformanceCosts::ShaderReferenceMask()) {
		const auto definition = std::to_string(reference);
		if (!snapshot.canonicalText.empty())
			snapshot.canonicalText += ";";
		snapshot.canonicalText += "CSX_PERF_REFERENCE_FLAGS=" + definition;
		snapshot.defines.emplace_back("CSX_PERF_REFERENCE_FLAGS", definition);
	}
#endif
	auto immutableSnapshot =
		std::make_shared<const ShaderDefinesSnapshot>(std::move(snapshot));
	shaderDefinesSnapshot.store(immutableSnapshot, std::memory_order_release);
	shaderDefinesGeneration.fetch_add(1, std::memory_order_release);
	logger::debug("Shader Defines set to {}", immutableSnapshot->canonicalText);
}

std::shared_ptr<const State::ShaderDefinesSnapshot> State::GetShaderDefinesSnapshot() const
{
	return shaderDefinesSnapshot.load(std::memory_order_acquire);
}

bool State::ShaderEnabled(const RE::BSShader::Type a_type)
{
	if (globals::features::reverseZ.IsActive() && SIE::ShaderCache::IsSupportedShader(a_type))
		return true;
	if (a_type > RE::BSShader::Type::None && a_type < RE::BSShader::Type::Total) {
		return enabledClasses[magic_enum::enum_integer(a_type) - 1];
	}
	return false;
}

bool State::IsShaderEnabled(const RE::BSShader& a_shader)
{
	return ShaderEnabled(a_shader.shaderType.get());
}

bool State::IsDeveloperMode()
{
	return GetLogLevel() <= spdlog::level::debug;
}

void State::ModifyRenderTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
{
	if (globals::features::upscaling.AdjustVRRenderScaleRenderTargetProperties(a_target, a_properties)) {
		logger::debug(
			"[Upscaling] Adjusted {} render target properties to {}x{} for VR render scale.",
			magic_enum::enum_name(a_target),
			a_properties->width,
			a_properties->height);
	}

	a_properties->supportUnorderedAccess = true;
	logger::debug("Adding UAV access to {}", magic_enum::enum_name(a_target));
}

void State::CheckTypedUAVLoadSupport()
{
	auto device = globals::d3d::device;
	if (!device) {
		logger::warn("[TypedUAVLoad] Device unavailable; skipping format support probe.");
		return;
	}

	// Formats this codebase does typed UAV loads on (RWTexture<T> read via subscript).
	// Identified by static analysis; keep in sync with new typed reads.
	// All require the optional D3D11 feature D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD —
	// guaranteed only for R32_FLOAT/R32_UINT/R32_SINT, otherwise gated by
	// D3D11_FEATURE_DATA_D3D11_OPTIONS2.TypedUAVLoadAdditionalFormats (FL12+).
	struct FormatEntry
	{
		DXGI_FORMAT format;
		const char* name;
		const char* usage;
	};
	static const FormatEntry kFormats[] = {
		{ DXGI_FORMAT_R11G11B10_FLOAT, "R11G11B10_FLOAT", "Dynamic Cubemaps (envCapture/Raw/Position) — non-HDR" },
		{ DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", "Dynamic Cubemaps (HDR), Skylighting outProbeArray" },
		{ DXGI_FORMAT_R16G16_UNORM, "R16G16_UNORM", "Terrain Shadows (RWTexShadowHeights)" },
		{ DXGI_FORMAT_R16G16_FLOAT, "R16G16_FLOAT", "VR Stereo Blend (kMOTION_VECTOR reprojection)" },
		{ DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", "HDR Display UI brightness (uiTexture)" },
		{ DXGI_FORMAT_R16_UINT, "R16_UINT", "Skylighting accumulation and shadow sample cursor (outAccumFramesArray)" },
		{ DXGI_FORMAT_R16_FLOAT, "R16_FLOAT", "Vanilla volumetric lighting density (DensityRW)" },
	};

	bool anyUnsupported = false;
	logger::info("[TypedUAVLoad] Probing per-format UAV typed-load support:");
	for (const auto& entry : kFormats) {
		D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support2{};
		support2.InFormat = entry.format;
		HRESULT hr = device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support2, sizeof(support2));
		if (FAILED(hr)) {
			logger::warn("[TypedUAVLoad] {} ({}): CheckFeatureSupport failed (hr=0x{:08x})", entry.name, entry.usage, static_cast<uint32_t>(hr));
			anyUnsupported = true;
			continue;
		}
		const bool supported = (support2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
		if (supported) {
			logger::info("[TypedUAVLoad] {} — supported ({})", entry.name, entry.usage);
		} else {
			logger::warn("[TypedUAVLoad] {} — UNSUPPORTED ({})", entry.name, entry.usage);
			anyUnsupported = true;
		}
	}

	if (anyUnsupported) {
		logger::warn(
			"[TypedUAVLoad] One or more required formats lack typed-UAV-load support on this GPU. "
			"Affected features will read undefined data and may produce visual artifacts. "
			"Consider disabling: Dynamic Cubemaps, Grass Collision, Terrain Shadows, Skylighting, HDR Display, VR Stereo Optimisations.");
	}
}

void State::SetupResources()
{
	for (auto& c : drawCalls)
		c = 0;
	for (auto& c : smoothDrawCalls)
		c = 0;
	for (auto& ft : frameTimePerType)
		ft = 0.0f;
	for (auto& sft : smoothFrameTimePerType)
		sft = 0.0f;

	frameTimingActive = false;

	delete permutationCB;
	permutationCB = nullptr;
	delete sharedDataCB;
	sharedDataCB = nullptr;
	delete featureDataCB;
	featureDataCB = nullptr;
	pPerf = nullptr;
	d3dAnnotationsActive = false;
	drawAnnotationsActive = false;
#ifdef TRACY_ENABLE
	if (tracyCtx) {
		TracyD3D11Destroy(tracyCtx);
		tracyCtx = nullptr;
	}
#endif

	permutationCB = new ConstantBuffer(ConstantBufferDesc<PermutationCB>(), "State::PermutationCB");
	sharedDataCB = new ConstantBuffer(ConstantBufferDesc<SharedDataCB>(), "State::SharedDataCB");

	const auto featureDataSize = GetFeatureBufferData(false).second;
	featureDataCB = new ConstantBuffer(ConstantBufferDesc((uint32_t)featureDataSize), "State::FeatureDataCB");

	// Grab main texture to get resolution
	// VR cannot use viewport->screenWidth/Height as it's the desktop preview window's resolution and not HMD
	screenSize = GetMainRenderTargetSize();
	if (globals::d3d::context) {
		globals::d3d::context->QueryInterface(
			__uuidof(REX::W32::ID3DUserDefinedAnnotation),
			reinterpret_cast<void**>(pPerf.ReleaseAndGetAddressOf()));
	}

	RefreshDrawAnnotations();

	if (globals::profiler && globals::d3d::device && globals::d3d::context) {
		globals::profiler->Initialize(globals::d3d::device, globals::d3d::context, !globals::game::isVR);
		if (frameAnnotations) {
			globals::profiler->SetPerfEventCallbacks(
				[this](std::string_view a_title) { BeginPerfEvent(a_title); },
				[this](std::string_view) { EndPerfEvent(); });
		} else {
			globals::profiler->SetPerfEventCallbacks({}, {});
		}
	}

	featureLevel = globals::d3d::device->GetFeatureLevel();
	setupResourcesDevice = globals::d3d::device;
	setupResourcesContext = globals::d3d::context;

	tracyCtx = TracyD3D11Context(globals::d3d::device, globals::d3d::context);
#ifdef TRACY_ENABLE
	Feature::SetTracyCtx(tracyCtx);
#endif
}

void State::ModifyShaderLookup(const RE::BSShader& a_shader, uint& a_vertexDescriptor, uint& a_pixelDescriptor, bool a_forceDeferred)
{
	auto deferred = globals::deferred;
	const auto categoryFlag = SIE::ShaderCache::GetCharacterCategoryFlag(a_shader.shaderType.get());
	a_vertexDescriptor &= ~categoryFlag;
	a_pixelDescriptor &= ~categoryFlag;
	if ((deferred->deferredPass || a_forceDeferred) && deferred->IsCharacterCategoryEnabled())
		a_pixelDescriptor |= categoryFlag;

	if (a_shader.shaderType.get() != RE::BSShader::Type::Utility && a_shader.shaderType.get() != RE::BSShader::Type::ImageSpace) {
		switch (a_shader.shaderType.get()) {
		case RE::BSShader::Type::Lighting:
			{
				if (globals::features::truePBR.loaded)
					a_pixelDescriptor = SIE::ShaderCache::NormalizeLightingPixelMaterialDescriptor(a_pixelDescriptor);
				a_vertexDescriptor &= ~((uint32_t)SIE::ShaderCache::LightingShaderFlags::AdditionalAlphaMask |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::AmbientSpecular |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::DoAlphaTest |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::ShadowDir |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::DefShadow |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::CharacterLight |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::RimLighting |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::SoftLighting |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::BackLighting |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::Specular |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::AnisoLighting |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::BaseObjectIsSnow |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::Snow |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::TruePbr |
										(uint32_t)SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);

				a_pixelDescriptor &= ~((uint32_t)SIE::ShaderCache::LightingShaderFlags::AmbientSpecular |
									   (uint32_t)SIE::ShaderCache::LightingShaderFlags::ShadowDir |
									   (uint32_t)SIE::ShaderCache::LightingShaderFlags::DefShadow |
									   (uint32_t)SIE::ShaderCache::LightingShaderFlags::CharacterLight |
									   (uint32_t)SIE::ShaderCache::LightingShaderFlags::BaseObjectIsSnow);
				{
					const auto technique = SIE::ShaderCache::GetLightingTechnique(a_pixelDescriptor);
					if (technique != SIE::ShaderCache::LightingShaderTechniques::LODLand &&
						technique != SIE::ShaderCache::LightingShaderTechniques::LODLandNoise &&
						technique != SIE::ShaderCache::LightingShaderTechniques::LODObjects &&
						technique != SIE::ShaderCache::LightingShaderTechniques::LODObjectHD)
						a_pixelDescriptor &= ~((uint32_t)SIE::ShaderCache::LightingShaderFlags::Specular |
											   (uint32_t)SIE::ShaderCache::LightingShaderFlags::SoftLighting |
											   (uint32_t)SIE::ShaderCache::LightingShaderFlags::RimLighting |
											   (uint32_t)SIE::ShaderCache::LightingShaderFlags::BackLighting);
				}

				if (a_pixelDescriptor & (uint32_t)SIE::ShaderCache::LightingShaderFlags::AdditionalAlphaMask) {
					a_pixelDescriptor |= (uint32_t)SIE::ShaderCache::LightingShaderFlags::DoAlphaTest;
					a_pixelDescriptor &= ~(uint32_t)SIE::ShaderCache::LightingShaderFlags::AdditionalAlphaMask;
				}

				a_pixelDescriptor &= ~((uint32_t)SIE::ShaderCache::LightingShaderFlags::Snow);

				if (deferred->deferredPass || a_forceDeferred)
					a_pixelDescriptor |= (uint32_t)SIE::ShaderCache::LightingShaderFlags::Deferred;

				{
					const auto technique = SIE::ShaderCache::GetLightingTechnique(a_vertexDescriptor);
					if (technique == SIE::ShaderCache::LightingShaderTechniques::Glowmap ||
						technique == SIE::ShaderCache::LightingShaderTechniques::Parallax ||
						technique == SIE::ShaderCache::LightingShaderTechniques::Facegen ||
						technique == SIE::ShaderCache::LightingShaderTechniques::FacegenRGBTint ||
						technique == SIE::ShaderCache::LightingShaderTechniques::LODObjects ||
						technique == SIE::ShaderCache::LightingShaderTechniques::LODObjectHD ||
						technique == SIE::ShaderCache::LightingShaderTechniques::MultiIndexSparkle ||
						technique == SIE::ShaderCache::LightingShaderTechniques::Hair)
						a_vertexDescriptor &= ~(0x3F << 24);
				}

				{
					const auto technique = SIE::ShaderCache::GetLightingTechnique(a_pixelDescriptor);
					if (technique == SIE::ShaderCache::LightingShaderTechniques::Glowmap)
						a_pixelDescriptor &= ~(0x3F << 24);
				}
			}
			break;
		case RE::BSShader::Type::Grass:
			{
				const auto noCollision = uint32_t(SIE::ShaderCache::GrassShaderFlags::NoCollision);
				const auto basicCollision = uint32_t(SIE::ShaderCache::GrassShaderFlags::BasicCollision);
				a_vertexDescriptor &= ~(noCollision | basicCollision);
				a_pixelDescriptor &= ~(noCollision | basicCollision);
				const auto mode = globals::features::grassCollision.GetVertexMode();
				if (mode == GrassCollisionMode::Mode::Disabled)
					a_vertexDescriptor |= noCollision;
				else if (mode == GrassCollisionMode::Mode::Basic)
					a_vertexDescriptor |= basicCollision;
			}
			break;
		case RE::BSShader::Type::Water:
			{
				// Keep resource readiness in the descriptor so queued compiles retain their variant.
				const auto nativeWater = (uint32_t)SIE::ShaderCache::WaterShaderFlags::NativeWater;
				a_vertexDescriptor &= ~nativeWater;
				a_pixelDescriptor &= ~nativeWater;
				if (globals::features::unifiedWater.RequiresVanillaWaterShaders()) {
					a_vertexDescriptor |= nativeWater;
					a_pixelDescriptor |= nativeWater;
				}
				auto flags = ~((uint32_t)SIE::ShaderCache::WaterShaderFlags::Reflections |
							   (uint32_t)SIE::ShaderCache::WaterShaderFlags::Cubemap |
							   (uint32_t)SIE::ShaderCache::WaterShaderFlags::Interior);
				a_vertexDescriptor &= flags;
				a_pixelDescriptor &= flags;
				// Pixel displacement reads the original wading bit from the permutation buffer.
				a_pixelDescriptor &= ~static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::Wading);
			}
			break;
		case RE::BSShader::Type::Effect:
			{
				// Native setup and the permutation buffer retain the original material flags.
				a_vertexDescriptor &= ~SIE::ShaderCache::EffectVertexIgnoredFlags;
				a_pixelDescriptor &= ~SIE::ShaderCache::EffectPixelIgnoredFlags;

				if (deferred->deferredPass || a_forceDeferred)
					a_pixelDescriptor |= (uint32_t)SIE::ShaderCache::EffectShaderFlags::Deferred;
			}
			break;
		case RE::BSShader::Type::DistantTree:
			{
				if (deferred->deferredPass || a_forceDeferred)
					a_pixelDescriptor |= (uint32_t)SIE::ShaderCache::DistantTreeShaderFlags::Deferred;
			}
			break;
		case RE::BSShader::Type::Sky:
			{
				if (deferred->deferredPass || a_forceDeferred)
					a_pixelDescriptor |= 256;
			}
			break;
		}
	} else if (a_shader.shaderType.get() == RE::BSShader::Type::Utility) {
		a_vertexDescriptor &= ~static_cast<uint32_t>(SIE::ShaderCache::UtilityShaderFlags::TruePbr);
	}
}

namespace
{
	// Annotation labels are ASCII. Reusing the destination avoids a wide-string
	// allocation at every draw while preserving the existing byte-wise widening.
	const wchar_t* WidenAnnotation(std::wstring& a_buffer, std::string_view a_title)
	{
		a_buffer.resize(a_title.size());
		std::copy(a_title.begin(), a_title.end(), a_buffer.begin());
		return a_buffer.c_str();
	}
}

uint8_t State::GetPerfEventConsumers() const
{
	uint8_t consumers = d3dAnnotationsActive ? D3DConsumer : 0;
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	if (NvPerf::RangesActive())
		consumers |= NvPerfConsumer;
#endif
#ifdef TRACY_SUPPORT
	if (TracyIsConnected)
		consumers |= TracyConsumer;
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (CSX::Diagnostics::GpuCrash::IsEnabled())
		consumers |= CrashConsumer;
#endif
	return consumers;
}

bool State::PerfEventsConsumed() const
{
	return GetPerfEventConsumers() != 0;
}

bool State::DrawEventsConsumed() const
{
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	if (NvPerf::RangesActive())
		return true;
#endif
	return frameAnnotations && d3dAnnotationsActive;
}

bool State::AnnotateDraws() const
{
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	if (NvPerf::RangesActive())
		return true;
#endif
	return frameAnnotations && PerfEventsConsumed();
}

void State::RefreshDrawAnnotations()
{
	d3dAnnotationsActive = pPerf.Get() &&
	                       (pPerf->GetStatus() || GetModuleHandleW(L"renderdoc.dll") || GetModuleHandleW(L"WinPixGpuCapturer.dll"));
	drawAnnotationsActive = DrawEventsConsumed();
}

void State::BeginDrawEvent(std::string_view title)
{
	auto& scope = drawEventScopes.emplace_back();
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	scope.nvPerf = NvPerf::RangesActive();
	if (scope.nvPerf)
		NvPerf::PushRange(title);
#endif
	// Retain the exact annotation interface so resource replacement cannot mispair scopes.
	if (d3dAnnotationsActive) {
		scope.annotation = pPerf;
		thread_local std::wstring wideTitle;
		scope.annotation->BeginEvent(WidenAnnotation(wideTitle, title));
	}
}

void State::EndDrawEvent()
{
	if (drawEventScopes.empty()) {
		logger::warn("EndDrawEvent called without a matching BeginDrawEvent");
		return;
	}
	auto scope = std::move(drawEventScopes.back());
	drawEventScopes.pop_back();
	if (scope.annotation.Get())
		scope.annotation->EndEvent();
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	if (scope.nvPerf)
		NvPerf::PopRange();
#endif
}

void State::BeginPerfEvent(std::string_view title)
{
	BeginPerfEventForConsumers(title, GetPerfEventConsumers());
}

void State::BeginPerfEventForConsumers(std::string_view title, uint8_t consumers)
{
	// Empty entries keep nesting balanced when consumers attach inside an inactive scope.
	auto& scope = perfEventScopes.emplace_back();
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (consumers & CrashConsumer)
		scope.crashPass = CSX::Diagnostics::GpuCrash::BeginPass(title);
#endif
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	scope.nvPerf = (consumers & NvPerfConsumer) != 0;
	if (scope.nvPerf)
		NvPerf::PushRange(title);
#endif
#ifdef TRACY_SUPPORT
	if (consumers & TracyConsumer) {
		const auto srcloc = ___tracy_alloc_srcloc_name(
			static_cast<uint32_t>(__LINE__),
			__FILE__, sizeof(__FILE__) - 1,
			__func__, sizeof(__func__) - 1,
			title.data(), title.size(),
			0);
		scope.tracyZone = ___tracy_emit_zone_begin_alloc(srcloc, true);
		scope.tracy = true;
	}
#endif
	if (consumers & D3DConsumer) {
		scope.annotation = pPerf;
		thread_local std::wstring wideTitle;
		scope.annotation->BeginEvent(WidenAnnotation(wideTitle, title));
	}
}

void State::EndPerfEvent()
{
	if (perfEventScopes.empty()) {
		logger::warn("EndPerfEvent called without a matching BeginPerfEvent");
		return;
	}
	auto scope = std::move(perfEventScopes.back());
	perfEventScopes.pop_back();
	if (scope.annotation.Get())
		scope.annotation->EndEvent();
#ifdef TRACY_SUPPORT
	if (scope.tracy)
		TracyCZoneEnd(scope.tracyZone);
#endif
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
	if (scope.nvPerf)
		NvPerf::PopRange();
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::GpuCrash::EndPass(scope.crashPass);
#endif
}

void State::SetPerfMarker(std::string_view title)
{
	if (PerfMarkersConsumed()) {
		thread_local std::wstring wideMarker;
		pPerf->SetMarker(WidenAnnotation(wideMarker, title));
	}
}

void State::SetAdapterDescription(const std::wstring& description)
{
	adapterDescription = stl::utf16_to_utf8(description).value_or("<GPU name conversion failed>");
}

void State::UpdateWaterData(SharedDataCB& a_data, bool a_inWorld)
{
	const bool hasOrigin = globals::game::shadowState != nullptr;
	const auto origin = hasOrigin ? Util::GetEyePosition(0) : RE::NiPoint3{};
	if (a_inWorld) {
		worldWaterDataValid = false;
		if (hasOrigin && std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z)) {
			for (int i = -2; i <= 2; ++i) {
				for (int k = -2; k <= 2; ++k) {
					const int waterTile = (i + 2) + ((k + 2) * 5);
					worldWaterData[waterTile] = Util::TryGetWaterData(static_cast<float>(i) * 4096.0f, static_cast<float>(k) * 4096.0f);
				}
			}
			worldWaterDataOrigin = origin;
			worldWaterDataFrame = frameCount;
			worldWaterDataValid = true;
		}
	}

	if (hasOrigin && worldWaterDataValid && worldWaterDataFrame == frameCount &&
		worldWaterDataOrigin.x == origin.x && worldWaterDataOrigin.y == origin.y && worldWaterDataOrigin.z == origin.z) {
		std::copy(std::begin(worldWaterData), std::end(worldWaterData), a_data.WaterData);
	} else {
		// Zero is a valid eye-height water plane, so unavailable samples must use the sentinel.
		std::fill(std::begin(a_data.WaterData), std::end(a_data.WaterData), float4(1.0f, 1.0f, 1.0f, -std::numeric_limits<float>::max()));
	}
}

bool State::CanUpdateMenuSharedData() const
{
	if (!globals::shaderCache || !globals::shaderCache->IsEnabled() ||
		!globals::d3d::device || !globals::d3d::context ||
		setupResourcesDevice != globals::d3d::device || setupResourcesContext != globals::d3d::context ||
		!sharedDataCB || !featureDataCB || !globals::game::renderer ||
		!globals::game::graphicsState || !globals::game::shadowState ||
		!globals::game::cameraNear || !globals::game::cameraFar ||
		!std::isfinite(screenSize.x) || !std::isfinite(screenSize.y) || screenSize.x <= 0 || screenSize.y <= 0)
		return false;

	const float nearPlane = *globals::game::cameraNear;
	const float farPlane = *globals::game::cameraFar;
	if (!std::isfinite(nearPlane) || !std::isfinite(farPlane) || nearPlane <= 0 || farPlane <= nearPlane)
		return false;

	const auto* shaderManager = globals::game::smState;
	const auto* scene = shaderManager ? shaderManager->shadowSceneNode[0] : nullptr;
	const auto* sun = scene ? scene->GetRuntimeData().sunLight : nullptr;
	return sun && skyrim_cast<RE::NiDirectionalLight*>(sun->light.get());
}

void State::UpdateSharedData([[maybe_unused]] bool a_inWorld, [[maybe_unused]] bool a_prepass)
{
	{
		SharedDataCB data{};

		const auto shaderManager = globals::game::smState;
		const RE::NiTransform& dalcTransform = shaderManager->directionalAmbientTransform;

		// Loading-screen frames can outlive the sun; shaders still need a nonzero direction.
		data.DirLightDirection = { 0.0f, 0.0f, 1.0f, 0.0f };
		const auto* shadowSceneNode = shaderManager->shadowSceneNode[0];
		const auto* sunLight = shadowSceneNode ? shadowSceneNode->GetRuntimeData().sunLight : nullptr;
		if (auto* dirLight = sunLight ? skyrim_cast<RE::NiDirectionalLight*>(sunLight->light.get()) : nullptr) {
			auto& lightRuntimeData = dirLight->GetLightRuntimeData();
			data.DirLightColor = { lightRuntimeData.diffuse.red, lightRuntimeData.diffuse.green, lightRuntimeData.diffuse.blue, 1.0f };
			data.DirLightColor *= lightRuntimeData.fade;

			if (const auto* imageSpaceManager = RE::ImageSpaceManager::GetSingleton())
				data.DirLightColor *= imageSpaceManager->GetImageSpaceData().baseData.hdr.sunlightScale;

			const auto& direction = dirLight->GetWorldDirection();
			data.DirLightDirection = { -direction.x, -direction.y, -direction.z, 0.0f };
			data.DirLightDirection.Normalize();
		}

		data.CameraData = Util::GetCameraData();
		data.BufferDim = { screenSize.x, screenSize.y, 1.0f / screenSize.x, 1.0f / screenSize.y };
		data.Timer = timer;

		auto temporal = Util::GetTemporal();

		data.FrameCount = frameCount * temporal;
		data.FrameCountAlwaysActive = frameCount;

		UpdateWaterData(data, a_inWorld);

		// Fallback water height for the VR analytical mask when tile 12 returns the sentinel.
		// Uses player->GetWaterHeight() (reads relevantWaterHeight from LOADED_REF_DATA,
		// then falls back to the cell water height) when it is valid.
		// Covers both interior water (where TES::GetWaterHeight returns -NI_INFINITY) and exterior
		// partial submersion. Stored as eye-0 camera-relative Z to match WaterData[].w.
		data.WaterSystemHeight = -RE::NI_INFINITY;
		if (globals::game::isVR) {
			if (auto player = RE::PlayerCharacter::GetSingleton()) {
				auto waterSystem = globals::game::waterSystem;
				const bool waterSystemInWater = waterSystem &&
				                                (waterSystem->playerUnderwater || waterSystem->partiallyUnderwater);
				float worldHeight = player->GetWaterHeight();
				if (worldHeight <= -RE::NI_INFINITY && waterSystemInWater) {
					worldHeight = waterSystem->underwaterHeight;
				}
				if (worldHeight > -RE::NI_INFINITY) {
					auto eye0Pos = Util::GetEyePosition(0);
					data.WaterSystemHeight = worldHeight - eye0Pos.z;
				}
			}
		}

		data.InInterior = Util::IsInterior();

		if (globals::game::sky)
			data.HideSky = globals::game::sky->flags.any(RE::Sky::Flags::kHideSky);
		else
			data.HideSky = false;

		data.InMapMenu = isMapMenuOpen;

		auto& upscaling = globals::features::upscaling;
		data.MipBias = upscaling.ResolveRuntimeMipBias(temporal);
		if (a_inWorld)
			TextureStreaming::Instance().CaptureWorldDemand(data.MipBias);
		data.RefractionScale = refractionScale;
		data.PBRMetalReflectionScale = pbrMetalReflectionScale;
		data.PBRMetalHighlightScale = pbrMetalHighlightScale;
		data.HasDirectionalShadows = HasDirectionalShadows();
		const auto& volumetricShadows = globals::features::volumetricShadows;
		data.VolumetricShadowsEnabled = volumetricShadows.loaded && volumetricShadows.settings.Enabled;
		const auto godrayProfile = a_inWorld ? globals::features::volumetricLighting.GetRuntimeGodrayProfile() : VolumetricLighting::GodrayProfile{};
		data.VolumetricLightingClarity = { a_inWorld ? globals::features::adaptiveBrightness.GetEffectiveVolumetricClarity() : AdaptiveBalanceGodray::kClarityDefault, godrayProfile.ShaftIntensity, 0, 0 };
		data.VolumetricLightingOpacity = godrayProfile.Opacity;
		data.VolumetricLightingSaturation = godrayProfile.Saturation;
		data.VolumetricLightingCustomColor = {
			godrayProfile.CustomColorRed, godrayProfile.CustomColorGreen,
			godrayProfile.CustomColorBlue, godrayProfile.CustomColorContribution
		};

		data.SSSHumanMaleIntensity = sssHumanMaleIntensity;
		data.SSSHumanMaleSaturation = sssHumanMaleSaturation;
		data.SSSHumanMaleBrightness = sssHumanMaleBrightness;
		data.SSSHumanMaleBaseSaturation = sssHumanMaleBaseSaturation;
		data.SSSHumanFemaleIntensity = sssHumanFemaleIntensity;
		data.SSSHumanFemaleSaturation = sssHumanFemaleSaturation;
		data.SSSHumanFemaleBrightness = sssHumanFemaleBrightness;
		data.SSSHumanFemaleBaseSaturation = sssHumanFemaleBaseSaturation;

		// DALC to SH
		const auto& m = dalcTransform.rotate;
		const auto& t = dalcTransform.translate;
		float3 dalcColors[6];
		dalcColors[0] = float3{ m.entry[0][0] + t.x, m.entry[1][0] + t.y, m.entry[2][0] + t.z };     // +X
		dalcColors[1] = float3{ -m.entry[0][0] + t.x, -m.entry[1][0] + t.y, -m.entry[2][0] + t.z };  // -X
		dalcColors[2] = float3{ m.entry[0][1] + t.x, m.entry[1][1] + t.y, m.entry[2][1] + t.z };     // +Y
		dalcColors[3] = float3{ -m.entry[0][1] + t.x, -m.entry[1][1] + t.y, -m.entry[2][1] + t.z };  // -Y
		dalcColors[4] = float3{ m.entry[0][2] + t.x, m.entry[1][2] + t.y, m.entry[2][2] + t.z };     // +Z
		dalcColors[5] = float3{ -m.entry[0][2] + t.x, -m.entry[1][2] + t.y, -m.entry[2][2] + t.z };  // -Z

		SphericalHarmonics::SH2Color dalcSH = SphericalHarmonics::DALCToSH(dalcColors);
		data.AmbientSHR = { dalcSH.r.c0, dalcSH.r.c1[0], dalcSH.r.c1[1], dalcSH.r.c1[2] };
		data.AmbientSHG = { dalcSH.g.c0, dalcSH.g.c1[0], dalcSH.g.c1[1], dalcSH.g.c1[2] };
		data.AmbientSHB = { dalcSH.b.c0, dalcSH.b.c1[0], dalcSH.b.c1[1], dalcSH.b.c1[2] };

		data.VRFoveationData0 = { FoveatedCommon::kCenterScaleMax, FoveatedCommon::kCenterFeather, 1.0f, FoveatedCommon::GetShaderMode(FoveatedCommon::DetailMode::Off) };
		data.VRFoveationModes = { 0.0f, 0.0f, 0.0f, 0.0f };
		data.VRFoveationCenterOffsets = { 0.0f, 0.0f, 0.0f, 0.0f };
		const auto& vr = globals::features::vr;
		const auto& dynamicCubemaps = globals::features::dynamicCubemaps;
		const auto& waterEffects = globals::features::waterEffects;
		const auto& wetnessEffects = globals::features::wetnessEffects;
		const auto& wetterness = globals::features::wetterness;
		const bool dynamicSSRActive = dynamicCubemaps.IsSSRRuntimeActive();
		const bool waterParallaxActive = vr.settings.EnableWaterParallaxFoveation && waterEffects.loaded;
		const bool wetnessEffectsActive = wetnessEffects.IsRuntimeActive();
		const bool wetternessFoveationActive =
			vr.settings.EnableWetternessFoveation &&
			wetterness.IsRuntimeProcessingActive() &&
			!wetnessEffectsActive;
		const bool anyFoveatedShaderDetailEnabled =
			vr.settings.EnableLightingFoveation ||
			(vr.settings.EnableSSRFoveation && dynamicSSRActive) ||
			waterParallaxActive ||
			wetternessFoveationActive;
		if (globals::game::isVR &&
			vr.loaded &&
			anyFoveatedShaderDetailEnabled &&
			upscaling.loaded) {
			const auto profile = upscaling.GetActiveUpscalingFoveatedProfile();
			if (profile.available) {
				const float centerScale = FoveatedCommon::ClampCenterScale(profile.sharedVisibleScale);
				const bool foveationActive = FoveatedCommon::IsActiveCoverage(centerScale);
				const float disabledFoveationMode = FoveatedCommon::GetShaderMode(FoveatedCommon::DetailMode::Off);
				const float lightingFoveationMode = FoveatedCommon::GetShaderMode(
					FoveatedCommon::GetDetailMode(vr.settings.EnableLightingFoveation, vr.settings.EnableLightingFoveationHardCutoff));
				const float ssrFoveationMode = FoveatedCommon::GetShaderMode(FoveatedCommon::GetDetailMode(
					vr.settings.EnableSSRFoveation && dynamicSSRActive,
					vr.settings.EnableSSRFoveationHardCutoff));
				const float waterParallaxFoveationMode = FoveatedCommon::GetShaderMode(FoveatedCommon::GetDetailMode(
					waterParallaxActive,
					vr.settings.EnableWaterParallaxFoveationHardCutoff));
				const float wetternessFoveationMode = FoveatedCommon::GetShaderMode(FoveatedCommon::GetDetailMode(
					wetternessFoveationActive,
					vr.settings.EnableWetternessFoveationHardCutoff));
				const float centerHorizontalScale = FoveatedCommon::ClampCenterHorizontalScale(profile.centerHorizontalScale);
				const float activeLightingMode = foveationActive ? lightingFoveationMode : disabledFoveationMode;
				data.VRFoveationData0 = { centerScale, profile.sharedVisibleFeather, centerHorizontalScale, activeLightingMode };
				data.VRFoveationModes = {
					foveationActive ? ssrFoveationMode : disabledFoveationMode,
					foveationActive ? waterParallaxFoveationMode : disabledFoveationMode,
					foveationActive ? wetternessFoveationMode : disabledFoveationMode,
					disabledFoveationMode
				};
				data.VRFoveationCenterOffsets = {
					profile.centerOffsets[0].x,
					profile.centerOffsets[0].y,
					profile.centerOffsets[1].x,
					profile.centerOffsets[1].y
				};
			}
		}

		sharedDataCB->Update(data);
	}

	UpdateFeatureData(a_inWorld);

	auto* srv = Util::GetCurrentSceneDepthSRV(true);
	globals::d3d::context->PSSetShaderResources(17, 1, &srv);
}

void State::UpdateFeatureData(bool a_inWorld)
{
	if (!featureDataCB)
		return;

	const auto [data, size] = GetFeatureBufferData(a_inWorld);
	featureDataCB->Update(data, size);
}

void State::ClearDisabledFeatures()
{
	disabledFeatures.clear();
}

bool State::SetFeatureDisabled(const std::string& featureName, bool isDisabled)
{
	bool wasPreviouslyDisabled = disabledFeatures.count(featureName) > 0 ? disabledFeatures[featureName] : false;  // Properly check if it exists
	disabledFeatures[featureName] = isDisabled;

	// Log the change
	if (wasPreviouslyDisabled != isDisabled) {
		logger::info("Set feature '{}' to: {}", featureName, isDisabled ? "Disabled" : "Enabled");
	} else {
		logger::info("Feature '{}' state remains: {}", featureName, isDisabled ? "Disabled" : "Enabled");
	}

	return disabledFeatures[featureName];  // Return the current state instead of the input parameter
}

bool State::IsFeatureDisabled(const std::string& featureName)
{
	return disabledFeatures.contains(featureName) && disabledFeatures[featureName];
}

std::unordered_map<std::string, bool>& State::GetDisabledFeatures()
{
	return disabledFeatures;
}

// --- Utility Method Implementations ---

void State::UpdateLightingShaderPermutation(RE::BSRenderPass* a_pass)
{
	constexpr auto additiveLighting = static_cast<uint32_t>(ExtraShaderDescriptors::AdditiveLighting);
	permutationData.ExtraShaderDescriptor &= ~additiveLighting;

	if (!a_pass || !a_pass->geometry)
		return;

	auto* alphaProperty = a_pass->geometry->GetGeometryRuntimeData().alphaProperty.get();
	if (alphaProperty && alphaProperty->GetAlphaBlending() &&
		alphaProperty->GetDestBlendMode() == RE::NiAlphaProperty::AlphaFunction::kOne) {
		permutationData.ExtraShaderDescriptor |= additiveLighting;
	}
}

void State::UpdateProjectedTexturePermutation(RE::BSRenderPass* a_pass)
{
	constexpr auto projectedTextureIsSRGB = static_cast<uint32_t>(ExtraFeatureDescriptors::ProjectedTextureIsSRGB);
	permutationData.ExtraFeatureDescriptor &= ~projectedTextureIsSRGB;
	if (!a_pass || !(currentPixelDescriptor & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ProjectedUV)))
		return;
	// Hair reuses the projected-UV bit for depth-writing decals.
	if ((0x3F & (currentPixelDescriptor >> 24)) == static_cast<uint32_t>(SIE::ShaderCache::LightingShaderTechniques::Hair))
		return;
	auto* shadowState = globals::game::shadowState;
	if (!shadowState)
		return;
	GET_INSTANCE_MEMBER(PSTexture, shadowState)
	if (auto* srv = PSTexture[3]) {
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		REX::W32::AsReal(srv)->GetDesc(&viewDesc);
		if (DirectX::IsSRGB(viewDesc.Format))
			permutationData.ExtraFeatureDescriptor |= projectedTextureIsSRGB;
	}
}

void State::UpdateSkyShaderPermutation(RE::BSRenderPass* a_pass)
{
	constexpr auto isMoon = static_cast<uint32_t>(ExtraFeatureDescriptors::IsMoon);
	permutationData.ExtraFeatureDescriptor &= ~isMoon;
	if (!a_pass || !a_pass->shaderProperty)
		return;
	const auto* property = static_cast<const RE::BSSkyShaderProperty*>(a_pass->shaderProperty);
	if (property->uiSkyObjectType == RE::BSSkyShaderProperty::SkyObject::SO_MOON)
		permutationData.ExtraFeatureDescriptor |= isMoon;
}

void State::UpdateEffectShaderPermutation(RE::BSRenderPass* a_pass)
{
	constexpr auto isAurora = static_cast<uint32_t>(ExtraShaderDescriptors::IsAurora);
	permutationData.ExtraShaderDescriptor &= ~isAurora;
	if (!a_pass || !a_pass->geometry ||
		!(currentVertexDescriptor & static_cast<uint32_t>(SIE::ShaderCache::EffectShaderFlags::SkyObject)))
		return;
	const auto sky = globals::game::sky;
	if (!sky || !sky->auroraRoot)
		return;
	for (const RE::NiAVObject* node = a_pass->geometry; node; node = node->parent) {
		if (node == sky->auroraRoot.get()) {
			permutationData.ExtraShaderDescriptor |= isAurora;
			return;
		}
	}
}

float State::GetTotalSmoothedDrawCalls() const
{
	return static_cast<float>(smoothDrawCalls[magic_enum::enum_integer(RE::BSShader::Type::Total)]);
}

bool State::HasDirectionalShadows() const
{
	if (!Util::IsInterior())
		return true;

	return globals::features::interiorSun.IsActiveInteriorSun();
}

void State::LoadTheme()
{
	// Load the active preset from SettingsUser.json (already read during State::Load)
	auto presetName = globals::menu->GetSettings().SelectedThemePreset;
	if (presetName.empty()) {
		logger::info("No active theme preset set; skipping preset load");
		return;
	}

	// Ensure default themes exist and theme manager has discovered themes
	globals::menu->CreateDefaultThemes();
	auto themeManager = ThemeManager::GetSingleton();
	if (themeManager && !themeManager->IsDiscovered()) {
		themeManager->DiscoverThemes();
	}

	logger::info("Loading active theme preset: '{}'", presetName);
	if (!globals::menu->LoadThemePreset(presetName)) {
		logger::warn("Failed to load preset '{}', attempting to fall back to 'Default'", presetName);
		if (globals::menu->LoadThemePreset("Default")) {
			globals::menu->GetSettings().SelectedThemePreset = "Default";
			logger::info("Fallback to 'Default' theme succeeded");
		} else {
			logger::warn("Fallback to 'Default' theme failed");
		}
	}
}
