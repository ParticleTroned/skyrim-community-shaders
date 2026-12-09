#include "AdaptiveBrightness.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/SettingsPage.h"
#include "Menu/SettingsSearch.h"
#include "Menu/VisualsProfiles.h"
#include "Presets/LocationSkyLighting.h"
#include "Presets/LookPack.h"
#include "Presets/LookScenes.h"

#include "Api/MainThreadDispatchPolicy.h"
#include "CSEditor/EditorWindow.h"
#include "Diagnostics/PerformanceCostExperiments.h"
#include "Globals.h"
#include "GrassOptimizations.h"
#include "GrassOptimizations/GrassBucketRenderer.h"
#include "InverseSquareLighting.h"
#include "LocationContext.h"
#include "Menu/VisualsWeather.h"
#include "SettingsMigrations.h"
#include "SkySync.h"
#include "State.h"
#include "UnderwaterDepthOfField.h"
#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/Finite.h"
#include "Utils/Form.h"
#include "Utils/Game.h"
#include "Utils/LocationLayers.h"
#include "Utils/PointLightFlags.h"
#include "Utils/RuntimeToggle.h"
#include "Utils/StringUtils.h"
#include "Utils/UI.h"
#include "WeatherColorAdjustment.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"
#include "WetternessLightingPolicy.h"

#include "RE/B/BGSLocation.h"
#include "RE/C/Console.h"
#include "RE/P/PlayerCharacter.h"
#include "RE/S/Sky.h"
#include "RE/T/TES.h"
#include "RE/T/TESClimate.h"
#include "RE/T/TESObjectCELL.h"
#include "RE/T/TESWeather.h"
#include "RE/T/TESWorldSpace.h"
#include "RE/U/UI.h"

#include <imgui_stdlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <utility>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	AdaptiveBrightness::WaterWindSettings,
	overrideEnabled,
	enabled,
	calmWaveMultiplier,
	strongWindWaveMultiplier)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	AdaptiveBrightness::ProfileSettings,
	brightness,
	contrast,
	saturation,
	advanced,
	bloomAdvanced,
	waterAdvanced,
	skyBrightnessMult,
	skySaturation,
	cloudBrightnessMult,
	cloudSaturation,
	fogIntensity,
	sunGlareIntensity,
	effectBrightness,
	skyStaticBrightness,
	skyStaticTransparency,
	directionalLightMult,
	pointLightMult,
	pointLightSaturation,
	pointLightCurve,
	fireIntensity,
	fireSaturation,
	fireCurve,
	linearPointLightMult,
	spotlightMult,
	linearSpotlightMult,
	omnidirectionalBulbMult,
	linearOmnidirectionalBulbMult,
	ambientMult,
	emitColorMult,
	glowmapMult,
	effectLightingMult,
	skyGammaOffset,
	cloudGammaOffset,
	fogGammaOffset,
	fogAlphaGammaOffset,
	waterGammaOffset,
	vlGammaOffset,
	bloom,
	bloomPresets,
	water,
	waterWind,
	grassPlacement,
	appearance)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	AdaptiveBrightness::LocationOverride,
	key,
	name,
	type,
	cocCode,
	profile,
	layered,
	skyLighting)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	AdaptiveBrightness::Settings,
	enabled,
	bloomEnabled,
	useAmbientEffectLighting,
	godrayFinalBrightness,
	volumetricClarity,
	godrays,
	moonReflectionStrength,
	dayStartHour,
	nightStartHour,
	transitionHours,
	smoothSameCellSceneChanges,
	globalProfile,
	depthOfField,
	imageSpaceTint,
	profiles,
	locationOverrides)

AdaptiveBrightness::ProfileSettings AdaptiveBrightness::ProfileSettings::AdjustmentDefaults()
{
	return {};
}

AdaptiveBrightness::ProfileSettings AdaptiveBrightness::ProfileSettings::GlobalDefaults()
{
	auto profile = AdjustmentDefaults();
	profile.advanced = true;
	profile.bloomAdvanced = true;
	profile.waterAdvanced = true;
	profile.waterWind.overrideEnabled = true;
	profile.waterWind.calmWaveMultiplier = 0.65f;
	profile.waterWind.strongWindWaveMultiplier = 1.35f;
	return profile;
}

AdaptiveBrightness::ProfileSettings AdaptiveBrightness::ProfileSettings::WeatherDefaults()
{
	auto profile = AdjustmentDefaults();
	profile.advanced = true;
	return profile;
}

namespace
{
	constexpr uint32_t kMaxVanillaPointLights = 7;
	constexpr uint32_t kFirstPointLightSceneIndex = 1;
	constexpr float kBrightnessMin = 0.25f;
	constexpr float kBrightnessMax = 2.0f;
	constexpr float kGammaOffsetMin = -1.0f;
	constexpr float kGammaOffsetMax = 1.0f;
	constexpr float kGlobalSkyBrightnessMax = 2.0f;
	constexpr float kSkySaturationMax = 2.0f;
	constexpr float kContrastMin = 0.5f;
	constexpr float kContrastMax = 2.0f;
	constexpr float kSaturationMax = 2.0f;
	constexpr float kPointLightCurveMin = 0.1f;
	constexpr float kPointLightCurveMax = 4.0f;
	constexpr float kFireCurveMin = 0.25f;
	constexpr float kFireCurveMax = 4.0f;
	constexpr float kGlobalLightingMultiplierMax = 5.0f;
	constexpr float kWaterWindMultiplierMin = 0.0f;
	constexpr float kWaterWindMultiplierMax = 2.0f;
	constexpr float kWaterWindSmoothingSeconds = 2.0f;
	constexpr float kMaxWaterWindSmoothingFrameTime = 0.25f;
	constexpr std::size_t kMaxOverrideHierarchyDepth = 64;

	using Profile = AdaptiveBrightness::Profile;

	bool UsesClassifiedPointLightMultipliers(const SharedLightingSettings& a_settings)
	{
		return a_settings.linearPointLightMult != a_settings.pointLightMult ||
		       a_settings.spotlightMult != 1.0f ||
		       a_settings.linearSpotlightMult != 1.0f ||
		       a_settings.omnidirectionalBulbMult != 1.0f ||
		       a_settings.linearOmnidirectionalBulbMult != 1.0f ||
		       AdaptiveBalanceAppearance::UsesClassifiedPointLights(a_settings.appearance);
	}

	constexpr std::array<Profile, AdaptiveBrightness::kProfileCount> kProfileOrder{
		Profile::ExteriorDay,
		Profile::ExteriorNight,
		Profile::Interior,
		Profile::Dungeon,
		Profile::Dwelling
	};

	constexpr std::array<const char*, AdaptiveBrightness::kProfileCount> kProfileNames{
		"Exterior Day",
		"Exterior Night",
		"Interior",
		"Dungeon",
		"Dwelling"
	};

	constexpr const char* kOverrideTypeLocation = "Location";
	constexpr const char* kOverrideTypeRegion = "Region";
	constexpr const char* kOverrideTypeCity = "City";
	constexpr const char* kOverrideTypeCell = "Cell";
	constexpr const char* kOverrideTypeWorldspace = "Worldspace";
	constexpr std::string_view kLocationOverridesFieldName = "locationOverrides";
	constexpr std::string_view kProfilesFieldName = "profiles";
	constexpr std::string_view kLegacyGlobalWaterAppearanceFieldName = SettingsMigrations::kLegacyWaterAppearanceSettingsKey;

	using ContextProfileScope = AdaptiveBrightness::ContextProfileScope;
	constexpr std::array kContextProfileOrder{
		ContextProfileScope::Worldspace,
		ContextProfileScope::Region,
		ContextProfileScope::City
	};

	constexpr std::size_t ContextScopeIndex(ContextProfileScope a_scope)
	{
		return static_cast<std::size_t>(a_scope);
	}
	static_assert(kContextProfileOrder.size() == ContextScopeIndex(ContextProfileScope::Count));

	constexpr const char* GetContextScopeTabLabel(ContextProfileScope a_scope)
	{
		switch (a_scope) {
		case ContextProfileScope::Worldspace:
			return "Worldspace";
		case ContextProfileScope::Region:
			return "Locations";
		case ContextProfileScope::City:
			return "Cities";
		default:
			return "Context";
		}
	}

	constexpr const char* GetContextScopeName(ContextProfileScope a_scope)
	{
		switch (a_scope) {
		case ContextProfileScope::Worldspace:
			return "Worldspace";
		case ContextProfileScope::Region:
			return "Location";
		case ContextProfileScope::City:
			return "City";
		default:
			return "Context";
		}
	}

	struct CurrentLocationForms
	{
		const RE::TESWorldSpace* worldspace = nullptr;
		const RE::BGSLocation* location = nullptr;
		const RE::TESObjectCELL* cell = nullptr;
	};

	const AdaptiveBrightness::LocationOverrideTarget* GetContextTarget(
		const AdaptiveBrightness::CurrentLocationOverrideTargets& a_targets,
		ContextProfileScope a_scope)
	{
		switch (a_scope) {
		case ContextProfileScope::Worldspace:
			return a_targets.worldspace ? &*a_targets.worldspace : nullptr;
		case ContextProfileScope::Region:
			return a_targets.region ? &*a_targets.region : nullptr;
		case ContextProfileScope::City:
			return a_targets.city ? &*a_targets.city : nullptr;
		default:
			return nullptr;
		}
	}

	constexpr const char* GetContextScopeDescription(ContextProfileScope a_scope)
	{
		switch (a_scope) {
		case ContextProfileScope::Worldspace:
			return "Applies throughout the current game worldspace and its child worldspaces.";
		case ContextProfileScope::Region:
			return "Applies throughout the current hold or regional location, such as The Reach or The Rift.";
		case ContextProfileScope::City:
			return "Applies throughout the current city, town, or settlement, such as Markarth or Riften.";
		default:
			return "Applies to the current contextual scope.";
		}
	}

	struct LocationOverrideImportStats
	{
		std::size_t imported = 0;
		std::size_t replaced = 0;
		std::size_t skipped = 0;
	};

	std::size_t ProfileIndex(Profile a_profile)
	{
		return std::clamp(
			static_cast<std::size_t>(a_profile),
			static_cast<std::size_t>(0),
			AdaptiveBrightness::kProfileCount - 1);
	}

	float SafeFinite(float a_value, float a_fallback)
	{
		return std::isfinite(a_value) ? a_value : a_fallback;
	}

	float ApplyRelativeValue(float a_base, float a_layer, float a_identity)
	{
		if (std::abs(a_identity) <= 0.0001f)
			return a_base + a_layer;

		return a_base * (a_layer / a_identity);
	}

	float ClampMultiplier(float a_value)
	{
		return std::clamp(SafeFinite(a_value, 1.0f), 0.0f, 10.0f);
	}

	float ClampGamma(float a_value)
	{
		return std::clamp(SafeFinite(a_value, 1.0f), 0.1f, 3.0f);
	}

	float ClampGammaOffset(float a_value)
	{
		return std::clamp(SafeFinite(a_value, 0.0f), kGammaOffsetMin, kGammaOffsetMax);
	}

	float ClampBrightness(float a_value)
	{
		return std::clamp(SafeFinite(a_value, 1.0f), kBrightnessMin, kBrightnessMax);
	}

	void SanitizeSharedLightingSettings(SharedLightingSettings& a_settings)
	{
		AdaptiveBalanceAppearance::Sanitize(a_settings.appearance);
		const SharedLightingSettings defaults{};
		const auto clamp = [](float a_value, float a_max, float a_default) {
			return std::clamp(SafeFinite(a_value, a_default), 0.0f, a_max);
		};

		a_settings.skyBrightness = clamp(a_settings.skyBrightness, kGlobalSkyBrightnessMax, defaults.skyBrightness);
		a_settings.skySaturation = clamp(a_settings.skySaturation, kSkySaturationMax, defaults.skySaturation);
		a_settings.cloudBrightness = clamp(a_settings.cloudBrightness, kGlobalSkyBrightnessMax, defaults.cloudBrightness);
		a_settings.cloudSaturation = clamp(a_settings.cloudSaturation, kSkySaturationMax, defaults.cloudSaturation);
		a_settings.fogIntensity = clamp(a_settings.fogIntensity, kGlobalLightingMultiplierMax, defaults.fogIntensity);
		a_settings.sunGlareIntensity = clamp(a_settings.sunGlareIntensity, kGlobalLightingMultiplierMax, defaults.sunGlareIntensity);
		a_settings.effectBrightness = clamp(a_settings.effectBrightness, kGlobalSkyBrightnessMax, defaults.effectBrightness);
		a_settings.skyStaticBrightness = clamp(a_settings.skyStaticBrightness, kGlobalSkyBrightnessMax, defaults.skyStaticBrightness);
		a_settings.skyStaticTransparency = clamp(a_settings.skyStaticTransparency, 1.0f, defaults.skyStaticTransparency);
		a_settings.contrast = Util::ClampFinite(a_settings.contrast, kContrastMin, kContrastMax, defaults.contrast);
		a_settings.saturation = clamp(a_settings.saturation, kSaturationMax, defaults.saturation);
		a_settings.ambientMult = ClampMultiplier(a_settings.ambientMult);
		a_settings.directionalLightMult = clamp(a_settings.directionalLightMult, kGlobalLightingMultiplierMax, defaults.directionalLightMult);
		a_settings.pointLightMult = clamp(a_settings.pointLightMult, kGlobalLightingMultiplierMax, defaults.pointLightMult);
		a_settings.pointLightSaturation = clamp(a_settings.pointLightSaturation, kSaturationMax, defaults.pointLightSaturation);
		a_settings.pointLightCurve = Util::ClampFinite(a_settings.pointLightCurve, kPointLightCurveMin, kPointLightCurveMax, defaults.pointLightCurve);
		a_settings.fireIntensity = clamp(a_settings.fireIntensity, kGlobalLightingMultiplierMax, defaults.fireIntensity);
		a_settings.fireSaturation = clamp(a_settings.fireSaturation, kSaturationMax, defaults.fireSaturation);
		a_settings.fireCurve = Util::ClampFinite(a_settings.fireCurve, kFireCurveMin, kFireCurveMax, defaults.fireCurve);
		a_settings.linearPointLightMult = clamp(a_settings.linearPointLightMult, kGlobalLightingMultiplierMax, defaults.linearPointLightMult);
		a_settings.spotlightMult = clamp(a_settings.spotlightMult, kGlobalLightingMultiplierMax, defaults.spotlightMult);
		a_settings.linearSpotlightMult = clamp(a_settings.linearSpotlightMult, kGlobalLightingMultiplierMax, defaults.linearSpotlightMult);
		a_settings.omnidirectionalBulbMult = clamp(a_settings.omnidirectionalBulbMult, kGlobalLightingMultiplierMax, defaults.omnidirectionalBulbMult);
		a_settings.linearOmnidirectionalBulbMult = clamp(a_settings.linearOmnidirectionalBulbMult, kGlobalLightingMultiplierMax, defaults.linearOmnidirectionalBulbMult);
	}

	float WrapHour(float a_hour)
	{
		if (!std::isfinite(a_hour))
			return 12.0f;

		auto wrapped = std::fmod(a_hour, 24.0f);
		if (wrapped < 0.0f)
			wrapped += 24.0f;

		return wrapped;
	}

	float HoursSince(float a_startHour, float a_currentHour)
	{
		auto delta = WrapHour(a_currentHour) - WrapHour(a_startHour);
		if (delta < 0.0f)
			delta += 24.0f;

		return delta;
	}

	float SmoothStep(float a_edge0, float a_edge1, float a_x)
	{
		if (a_edge1 <= a_edge0)
			return a_x >= a_edge1 ? 1.0f : 0.0f;

		const float t = std::clamp((a_x - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	bool IsValidFormKey(const std::string& a_key)
	{
		return !a_key.empty() && a_key != "Invalid";
	}

	bool ReadJsonPresetFile(const std::filesystem::path& path, json& document, std::string& error)
	{
		try {
			document = Presets::ReadProfileDocument(path);
			SettingsMigrations::MigrateAdaptiveBalanceRootLayer(document);
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
	}

	void SanitizeWaterWindSettings(AdaptiveBrightness::WaterWindSettings& a_settings);

	void ClampProfileSettings(AdaptiveBrightness::ProfileSettings& a_profile)
	{
		AdaptiveBalanceAppearance::Sanitize(a_profile.appearance);
		a_profile.brightness = ClampBrightness(a_profile.brightness);
		a_profile.contrast = Util::ClampFinite(a_profile.contrast, kContrastMin, kContrastMax, 1.0f);
		a_profile.saturation = Util::ClampFinite(a_profile.saturation, 0.0f, kSaturationMax, 1.0f);
		a_profile.skyBrightnessMult = ClampMultiplier(a_profile.skyBrightnessMult);
		a_profile.skySaturation = Util::ClampFinite(a_profile.skySaturation, 0.0f, kSkySaturationMax, 1.0f);
		a_profile.cloudBrightnessMult = ClampMultiplier(a_profile.cloudBrightnessMult);
		a_profile.cloudSaturation = Util::ClampFinite(a_profile.cloudSaturation, 0.0f, kSkySaturationMax, 1.0f);
		a_profile.fogIntensity = Util::ClampFinite(a_profile.fogIntensity, 0.0f, kGlobalLightingMultiplierMax, 1.0f);
		a_profile.sunGlareIntensity = Util::ClampFinite(a_profile.sunGlareIntensity, 0.0f, kGlobalLightingMultiplierMax, 1.0f);
		a_profile.skyStaticBrightness = Util::ClampFinite(a_profile.skyStaticBrightness, 0.0f, kGlobalSkyBrightnessMax, 1.0f);
		a_profile.effectBrightness = Util::ClampFinite(a_profile.effectBrightness, 0.0f, kGlobalSkyBrightnessMax, 1.0f);
		a_profile.skyStaticTransparency = Util::ClampFinite(a_profile.skyStaticTransparency, 0.0f, 1.0f, 0.0f);
		a_profile.directionalLightMult = ClampMultiplier(a_profile.directionalLightMult);
		a_profile.pointLightMult = ClampMultiplier(a_profile.pointLightMult);
		a_profile.pointLightSaturation = Util::ClampFinite(a_profile.pointLightSaturation, 0.0f, kSaturationMax, 1.0f);
		a_profile.pointLightCurve = Util::ClampFinite(a_profile.pointLightCurve, kPointLightCurveMin, kPointLightCurveMax, 1.0f);
		a_profile.fireIntensity = Util::ClampFinite(a_profile.fireIntensity, 0.0f, kGlobalLightingMultiplierMax, 1.0f);
		a_profile.fireSaturation = Util::ClampFinite(a_profile.fireSaturation, 0.0f, kSaturationMax, 1.0f);
		a_profile.fireCurve = Util::ClampFinite(a_profile.fireCurve, kFireCurveMin, kFireCurveMax, 1.0f);
		a_profile.linearPointLightMult = ClampMultiplier(a_profile.linearPointLightMult);
		a_profile.spotlightMult = ClampMultiplier(a_profile.spotlightMult);
		a_profile.linearSpotlightMult = ClampMultiplier(a_profile.linearSpotlightMult);
		a_profile.omnidirectionalBulbMult = ClampMultiplier(a_profile.omnidirectionalBulbMult);
		a_profile.linearOmnidirectionalBulbMult = ClampMultiplier(a_profile.linearOmnidirectionalBulbMult);
		a_profile.ambientMult = ClampMultiplier(a_profile.ambientMult);
		a_profile.emitColorMult = ClampMultiplier(a_profile.emitColorMult);
		a_profile.glowmapMult = ClampMultiplier(a_profile.glowmapMult);
		a_profile.effectLightingMult = ClampMultiplier(a_profile.effectLightingMult);
		a_profile.skyGammaOffset = ClampGammaOffset(a_profile.skyGammaOffset);
		a_profile.cloudGammaOffset = ClampGammaOffset(a_profile.cloudGammaOffset);
		a_profile.fogGammaOffset = ClampGammaOffset(a_profile.fogGammaOffset);
		a_profile.fogAlphaGammaOffset = ClampGammaOffset(a_profile.fogAlphaGammaOffset);
		a_profile.waterGammaOffset = ClampGammaOffset(a_profile.waterGammaOffset);
		a_profile.vlGammaOffset = ClampGammaOffset(a_profile.vlGammaOffset);
		Bloom::SanitizeProfile(a_profile.bloom);
		Bloom::SanitizePresets(a_profile.bloomPresets);
		a_profile.bloomPresets.profiles[a_profile.bloomPresets.selected] = a_profile.bloom;
		WaterAppearance::SanitizeProfile(a_profile.water);
		SanitizeWaterWindSettings(a_profile.waterWind);
	}

	void NormalizeBaseProfiles(std::array<AdaptiveBrightness::ProfileSettings, AdaptiveBrightness::kProfileCount>& a_profiles)
	{
		for (auto& profile : a_profiles)
			ClampProfileSettings(profile);
	}

	void NormalizeExteriorTimeSettings(AdaptiveBrightness::Settings& a_settings)
	{
		a_settings.dayStartHour = WrapHour(a_settings.dayStartHour);
		a_settings.nightStartHour = WrapHour(a_settings.nightStartHour);
		a_settings.transitionHours = std::clamp(SafeFinite(a_settings.transitionHours, 1.0f), 0.0f, 4.0f);
	}

	void SanitizeWaterWindSettings(AdaptiveBrightness::WaterWindSettings& a_settings)
	{
		const AdaptiveBrightness::WaterWindSettings defaults{};
		a_settings.calmWaveMultiplier = std::clamp(
			SafeFinite(a_settings.calmWaveMultiplier, defaults.calmWaveMultiplier),
			kWaterWindMultiplierMin,
			kWaterWindMultiplierMax);
		a_settings.strongWindWaveMultiplier = std::clamp(
			SafeFinite(a_settings.strongWindWaveMultiplier, defaults.strongWindWaveMultiplier),
			kWaterWindMultiplierMin,
			kWaterWindMultiplierMax);
	}

	float GetWaterWindWaveMultiplier(
		const AdaptiveBrightness::WaterWindSettings& a_settings,
		float a_windSpeed)
	{
		const float windSpeed = std::clamp(SafeFinite(a_windSpeed, 0.0f), 0.0f, 1.0f);
		return std::lerp(a_settings.calmWaveMultiplier, a_settings.strongWindWaveMultiplier, windSpeed);
	}

	template <class T, class ApplyLayer>
	T ApplyLocationLayers(
		const T& a_globalBase,
		T a_baseProfile,
		const std::vector<const AdaptiveBrightness::LocationOverride*>& a_layers,
		ApplyLayer&& a_applyLayer)
	{
		for (const auto* layer : a_layers) {
			if (!layer)
				continue;
			a_baseProfile = a_applyLayer(layer->layered ? a_baseProfile : a_globalBase, layer->profile);
		}
		return a_baseProfile;
	}

	template <class T>
	struct ComposedProfileBranches
	{
		T from;
		std::optional<T> to;
		float factor = 0.0f;
	};

	template <class T, class ApplyLayer>
	ComposedProfileBranches<T> ComposeProfileBranches(
		const T& a_globalBase,
		const AdaptiveBrightness::ActiveProfileBlend& a_activeProfiles,
		const std::vector<const AdaptiveBrightness::LocationOverride*>& a_locationLayers,
		ApplyLayer&& a_applyLayer,
		const AdaptiveBrightness::ProfileSettings* a_weatherLayer = nullptr)
	{
		const auto applyWeather = [&](const T& a_base) {
			return a_weatherLayer ? a_applyLayer(a_base, *a_weatherLayer) : a_base;
		};
		if (!a_activeProfiles.from)
			return { .from = applyWeather(a_globalBase) };

		const auto composeBranch = [&](const AdaptiveBrightness::ProfileSettings& a_profile) {
			return applyWeather(ApplyLocationLayers(
				a_globalBase,
				a_applyLayer(a_globalBase, a_profile),
				a_locationLayers,
				a_applyLayer));
		};
		auto from = composeBranch(*a_activeProfiles.from);
		if (!a_activeProfiles.to || a_activeProfiles.from == a_activeProfiles.to)
			return { .from = std::move(from) };

		return {
			.from = std::move(from),
			.to = composeBranch(*a_activeProfiles.to),
			.factor = std::clamp(SafeFinite(a_activeProfiles.factor, 0.0f), 0.0f, 1.0f)
		};
	}

	void NormalizeBaseSettings(AdaptiveBrightness::Settings& a_settings)
	{
		a_settings.godrayFinalBrightness = AdaptiveBalanceGodray::SanitizeFinalBrightness(a_settings.godrayFinalBrightness);
		a_settings.volumetricClarity = AdaptiveBalanceGodray::SanitizeClarity(a_settings.volumetricClarity);
		a_settings.godrays.exterior = VolumetricLightingTuning::SanitizeProfile(a_settings.godrays.exterior);
		a_settings.godrays.interior = VolumetricLightingTuning::SanitizeProfile(a_settings.godrays.interior);
		a_settings.moonReflectionStrength = Util::ClampFinite(a_settings.moonReflectionStrength,
			AdaptiveBrightness::kMoonReflectionStrengthMin, AdaptiveBrightness::kMoonReflectionStrengthMax, AdaptiveBrightness::kMoonReflectionStrengthDefault);
		AdaptiveBalanceDepthOfField::SanitizeSettings(a_settings.depthOfField);
		ImageSpaceTint::Sanitize(a_settings.imageSpaceTint);
		ClampProfileSettings(a_settings.globalProfile);
		a_settings.globalProfile.waterWind.overrideEnabled = true;
		NormalizeExteriorTimeSettings(a_settings);
		NormalizeBaseProfiles(a_settings.profiles);
	}

	float GetOptionalFloat(const json& a_json, const char* a_key, float a_fallback)
	{
		if (!a_json.is_object())
			return a_fallback;

		const auto it = a_json.find(a_key);
		if (it == a_json.end())
			return a_fallback;

		try {
			return SafeFinite(it->get<float>(), a_fallback);
		} catch (const json::exception&) {
			return a_fallback;
		}
	}

	bool GetOptionalBool(const json& a_json, const char* a_key, bool a_fallback)
	{
		if (!a_json.is_object())
			return a_fallback;

		const auto it = a_json.find(a_key);
		if (it == a_json.end())
			return a_fallback;
		if (it->is_boolean())
			return it->get<bool>();
		if (it->is_number_unsigned())
			return it->get<uint64_t>() != 0;
		if (it->is_number_integer())
			return it->get<int64_t>() != 0;
		if (it->is_number_float()) {
			const auto value = it->get<double>();
			return std::isfinite(value) ? value != 0.0 : a_fallback;
		}
		return a_fallback;
	}

	void NormalizeJsonObjectWithDefaults(json& a_value, const json& a_defaults)
	{
		if (!a_value.is_object() || !a_defaults.is_object())
			return;

		for (const auto& [key, defaultValue] : a_defaults.items()) {
			auto valueIt = a_value.find(key);
			if (valueIt == a_value.end())
				continue;

			if (defaultValue.is_object()) {
				if (!valueIt->is_object())
					*valueIt = defaultValue;
				else
					NormalizeJsonObjectWithDefaults(*valueIt, defaultValue);
			} else if (!SettingsMigrations::MatchesJsonSchema(*valueIt, defaultValue)) {
				*valueIt = defaultValue;
			}
		}
	}

	std::optional<Bloom::Profile> TryGetBloomProfile(const json& a_value)
	{
		if (!a_value.is_object())
			return std::nullopt;

		try {
			auto profile = a_value.get<Bloom::Profile>();
			Bloom::SanitizeProfile(profile);
			return profile;
		} catch (const json::exception&) {
			return std::nullopt;
		}
	}

	void SetProfileBloom(json& a_profile, const Bloom::Profile& a_bloom, bool a_advanced)
	{
		auto bloom = a_bloom;
		Bloom::SanitizeProfile(bloom);
		a_profile["bloom"] = bloom;
		a_profile["bloomAdvanced"] = a_advanced;
	}

	std::optional<WaterAppearance::Profile> TryGetWaterAppearanceProfile(json a_value)
	{
		if (!a_value.is_object())
			return std::nullopt;

		try {
			// Bound quality before the JSON serializer narrows it to an integer.
			if (auto qualityIt = a_value.find("ParallaxQuality"); qualityIt != a_value.end() && qualityIt->is_number()) {
				*qualityIt = static_cast<int>(Util::ClampFinite(
					qualityIt->get<double>(),
					static_cast<double>(WaterAppearance::Profile::kMinParallaxQuality),
					static_cast<double>(WaterAppearance::Profile::kMaxParallaxQuality),
					static_cast<double>(WaterAppearance::Profile::kDefaultParallaxQuality)));
			}
			auto profile = a_value.get<WaterAppearance::Profile>();
			WaterAppearance::SanitizeProfile(profile);
			return profile;
		} catch (const json::exception&) {
			return std::nullopt;
		}
	}

	void SetProfileWaterAppearance(json& a_profile, const WaterAppearance::Profile& a_water)
	{
		auto water = a_water;
		WaterAppearance::SanitizeProfile(water);
		a_profile["water"] = water;
	}

	void MigrateLegacyProfileLighting(json& a_profile)
	{
		if (!a_profile.is_object())
			return;
		SettingsMigrations::MigrateCloudProfileSettings(a_profile);

		if (const auto linearPointIt = a_profile.find("linearPointLightMult");
			linearPointIt != a_profile.end() && linearPointIt->is_number())
			return;

		if (const auto pointIt = a_profile.find("pointLightMult"); pointIt != a_profile.end() && pointIt->is_number())
			a_profile["linearPointLightMult"] = *pointIt;
	}

	void MigrateLegacyProfileWaterAppearance(
		json& a_profile,
		const WaterAppearance::Profile& a_globalProfile,
		bool a_hasLegacyGlobal,
		bool a_forceGlobal = false)
	{
		if (!a_profile.is_object())
			return;

		const auto waterIt = a_profile.find("water");
		const bool hasExplicitWater = waterIt != a_profile.end() && waterIt->is_object() &&
		                              GetOptionalBool(*waterIt, SettingsMigrations::kLegacyWaterProfileExplicitKey.data(), false);
		if ((!a_forceGlobal || hasExplicitWater) && waterIt != a_profile.end() && waterIt->is_object()) {
			// Preserve every supported profile field; missing or malformed values
			// inherit the legacy global value or the current default.
			json mergedWater = a_hasLegacyGlobal ? json(a_globalProfile) : json(WaterAppearance::Profile{});
			for (auto& [fieldName, value] : mergedWater.items()) {
				if (const auto fieldIt = waterIt->find(fieldName); fieldIt != waterIt->end() && SettingsMigrations::MatchesJsonSchema(*fieldIt, value))
					value = *fieldIt;
			}

			if (const auto nativeWater = TryGetWaterAppearanceProfile(std::move(mergedWater)))
				SetProfileWaterAppearance(a_profile, *nativeWater);
			else
				SetProfileWaterAppearance(a_profile, WaterAppearance::Profile{});
			return;
		}

		if (a_forceGlobal || a_hasLegacyGlobal) {
			SetProfileWaterAppearance(a_profile, a_globalProfile);
		} else if (waterIt != a_profile.end()) {
			// Do not let a malformed profile-native Water field reject the whole
			// profile or location override.
			SetProfileWaterAppearance(a_profile, WaterAppearance::Profile{});
		}
	}

	Bloom::Profile GetLegacyGlobalBloomProfile(const json& a_settings, bool& o_enabled)
	{
		o_enabled = false;
		auto profile = Bloom::Profile{};
		const auto bloomIt = a_settings.find("bloomEnhancement");
		if (bloomIt == a_settings.end() || !bloomIt->is_object())
			return profile;

		const auto& legacyBloom = *bloomIt;
		o_enabled = GetOptionalBool(legacyBloom, "Enabled", false);
		uint preset = 0;
		if (const auto presetIt = legacyBloom.find("SelectedPreset"); presetIt != legacyBloom.end()) {
			if (presetIt->is_number_unsigned())
				preset = static_cast<uint>(std::min<uint64_t>(presetIt->get<uint64_t>(), 2u));
			else if (presetIt->is_number_integer())
				preset = static_cast<uint>(std::clamp<int64_t>(presetIt->get<int64_t>(), 0, 2));
		}
		const char* profileName = preset == 1 ? "Fantasy" : preset == 2 ? "Dreamy" :
		                                                                  "Default";
		if (const auto profileIt = legacyBloom.find(profileName); profileIt != legacyBloom.end() && profileIt->is_object()) {
			try {
				profile = profileIt->get<Bloom::Profile>();
			} catch (const json::exception&) {
				profile = Bloom::GetPresetProfile(preset);
			}
		} else {
			profile = Bloom::GetPresetProfile(preset);
		}
		Bloom::SanitizeProfile(profile);
		return profile;
	}

	void MigrateLegacyProfileBloom(
		json& a_profile,
		const Bloom::Profile& a_globalProfile,
		bool a_globalEnabled,
		bool a_hasLegacyGlobal,
		bool a_forceGlobal = false)
	{
		if (!a_profile.is_object())
			return;

		const auto bloomIt = a_profile.find("bloom");
		const auto nativeBloom = bloomIt != a_profile.end() ? TryGetBloomProfile(*bloomIt) : std::nullopt;
		const auto advancedIt = a_profile.find("bloomAdvanced");
		const bool hasNativeAdvanced = advancedIt != a_profile.end() && advancedIt->is_boolean();
		const bool hasLegacyProfileFields =
			a_profile.contains("bloomOverride") || a_profile.contains("bloomEnabled");

		if (!a_forceGlobal && nativeBloom && (hasNativeAdvanced || !hasLegacyProfileFields)) {
			// A valid profile-native value wins over stale legacy fields that may
			// remain after layered settings or override merges. A partial native
			// profile is also valid: bloomAdvanced defaults to false.
			SetProfileBloom(a_profile, *nativeBloom, hasNativeAdvanced && advancedIt->get<bool>());
			a_profile.erase("bloomOverride");
			a_profile.erase("bloomEnabled");
			return;
		}

		if (!a_forceGlobal && !hasLegacyProfileFields &&
			(a_profile.contains("bloom") || a_profile.contains("bloomAdvanced"))) {
			// Do not let a malformed native Bloom field fail the entire feature load.
			SetProfileBloom(a_profile, Bloom::Profile{}, false);
			return;
		}

		if (!a_profile.contains("bloomOverride")) {
			if (a_forceGlobal || a_hasLegacyGlobal) {
				auto profile = a_globalProfile;
				if (!a_globalEnabled)
					profile.EnhancementIntensity = 0.0f;
				SetProfileBloom(a_profile, profile, false);
			}
			return;
		}

		const bool useProfileBloom = GetOptionalBool(a_profile, "bloomOverride", false);
		const bool profileBloomEnabled = GetOptionalBool(a_profile, "bloomEnabled", false);
		auto profile = a_globalProfile;
		if (useProfileBloom) {
			if (nativeBloom)
				profile = *nativeBloom;
			if (!profileBloomEnabled)
				profile.EnhancementIntensity = 0.0f;
		} else if (!a_globalEnabled) {
			profile.EnhancementIntensity = 0.0f;
		}

		SetProfileBloom(a_profile, profile, false);
		a_profile.erase("bloomOverride");
		a_profile.erase("bloomEnabled");
	}

	void NormalizeProfileArray(json& a_settings)
	{
		auto profilesIt = a_settings.find(kProfilesFieldName.data());
		if (profilesIt == a_settings.end())
			return;

		const json defaultProfiles = AdaptiveBrightness::Settings{}.profiles;
		if (!profilesIt->is_array()) {
			*profilesIt = defaultProfiles;
			return;
		}

		json normalizedProfiles = defaultProfiles;
		for (std::size_t index = 0; index < std::min(profilesIt->size(), normalizedProfiles.size()); ++index) {
			if (!(*profilesIt)[index].is_object())
				continue;
			normalizedProfiles[index] = (*profilesIt)[index];
			NormalizeJsonObjectWithDefaults(normalizedProfiles[index], defaultProfiles[index]);
		}
		*profilesIt = std::move(normalizedProfiles);
	}

	void NormalizeLocationOverrideArray(json& a_settings)
	{
		auto overridesIt = a_settings.find(kLocationOverridesFieldName.data());
		if (overridesIt == a_settings.end())
			return;
		if (!overridesIt->is_array()) {
			a_settings.erase(overridesIt);
			return;
		}

		const json defaultOverride = AdaptiveBrightness::LocationOverride{};
		json normalizedOverrides = json::array();
		for (const auto& locationOverride : *overridesIt) {
			if (!locationOverride.is_object())
				continue;
			auto normalizedOverride = locationOverride;
			NormalizeJsonObjectWithDefaults(normalizedOverride, defaultOverride);
			normalizedOverrides.push_back(std::move(normalizedOverride));
		}
		*overridesIt = std::move(normalizedOverrides);
	}

	void NormalizeAdaptiveBalanceSettings(json& a_settings)
	{
		if (!a_settings.is_object())
			return;

		const json defaults = AdaptiveBrightness::Settings{};
		for (const auto& [key, defaultValue] : defaults.items()) {
			if (key == kProfilesFieldName || key == kLocationOverridesFieldName)
				continue;
			auto valueIt = a_settings.find(key);
			if (valueIt == a_settings.end())
				continue;
			if (defaultValue.is_object()) {
				if (!valueIt->is_object())
					*valueIt = defaultValue;
				else
					NormalizeJsonObjectWithDefaults(*valueIt, defaultValue);
			} else if (!SettingsMigrations::MatchesJsonSchema(*valueIt, defaultValue)) {
				*valueIt = defaultValue;
			}
		}

		NormalizeProfileArray(a_settings);
		NormalizeLocationOverrideArray(a_settings);
	}

	json MigrateLegacyProfileSettings(const json& a_settings)
	{
		if (!a_settings.is_object())
			return a_settings;

		auto migrated = a_settings;
		const bool hasLegacyLightingToggle = migrated.contains("globalLightingEnabled") || migrated.contains("rendererControlsEnabled");
		const bool legacyLightingEnabled = GetOptionalBool(
			migrated,
			"globalLightingEnabled",
			GetOptionalBool(migrated, "rendererControlsEnabled", true));
		const auto legacyWaterWindIt = migrated.find("waterWind");
		const bool hasLegacyWaterWind = legacyWaterWindIt != migrated.end() && legacyWaterWindIt->is_object();
		const auto globalEnabledIt = migrated.find("globalProfileEnabled");
		const bool removedGlobalLayerWasDisabled =
			globalEnabledIt != migrated.end() && globalEnabledIt->is_boolean() && !globalEnabledIt->get<bool>();

		const auto existingGlobalProfileIt = migrated.find("globalProfile");
		json globalProfile = existingGlobalProfileIt != migrated.end() && existingGlobalProfileIt->is_object() ?
		                         *existingGlobalProfileIt :
		                         json::object();
		const auto setFallback = [&](const char* a_name, const json& a_value) {
			const auto valueIt = globalProfile.find(a_name);
			if (valueIt == globalProfile.end() || !SettingsMigrations::MatchesJsonSchema(*valueIt, a_value))
				globalProfile[a_name] = a_value;
		};

		if (hasLegacyLightingToggle)
			setFallback("advanced", legacyLightingEnabled);
		if (const auto lightingIt = migrated.find("lighting"); lightingIt != migrated.end() && lightingIt->is_object()) {
			constexpr std::array lightingFields{
				std::pair{ "skyBrightness", "skyBrightnessMult" },
				std::pair{ "directionalLightMult", "directionalLightMult" },
				std::pair{ "pointLightMult", "pointLightMult" },
				std::pair{ "linearPointLightMult", "linearPointLightMult" },
				std::pair{ "spotlightMult", "spotlightMult" },
				std::pair{ "linearSpotlightMult", "linearSpotlightMult" },
				std::pair{ "omnidirectionalBulbMult", "omnidirectionalBulbMult" },
				std::pair{ "linearOmnidirectionalBulbMult", "linearOmnidirectionalBulbMult" }
			};
			for (const auto& [legacyName, profileName] : lightingFields) {
				if (const auto valueIt = lightingIt->find(legacyName); valueIt != lightingIt->end() && valueIt->is_number())
					setFallback(profileName, *valueIt);
			}
		}

		if (hasLegacyWaterWind) {
			auto& globalWaterWind = globalProfile["waterWind"];
			if (!globalWaterWind.is_object())
				globalWaterWind = json::object();
			globalWaterWind["overrideEnabled"] = true;
			const json waterWindDefaults = AdaptiveBrightness::WaterWindSettings{};
			for (const auto* fieldName : { "enabled", "calmWaveMultiplier", "strongWindWaveMultiplier" }) {
				if (const auto valueIt = legacyWaterWindIt->find(fieldName); valueIt != legacyWaterWindIt->end()) {
					const auto defaultIt = waterWindDefaults.find(fieldName);
					const auto currentIt = globalWaterWind.find(fieldName);
					if (defaultIt != waterWindDefaults.end() &&
						SettingsMigrations::MatchesJsonSchema(*valueIt, *defaultIt) &&
						(currentIt == globalWaterWind.end() || !SettingsMigrations::MatchesJsonSchema(*currentIt, *defaultIt)))
						globalWaterWind[fieldName] = *valueIt;
				}
			}
		}
		if (removedGlobalLayerWasDisabled)
			globalProfile = AdaptiveBrightness::ProfileSettings::GlobalDefaults();
		SettingsMigrations::MigrateCloudProfileSettings(globalProfile);
		migrated["globalProfile"] = std::move(globalProfile);

		const auto legacyBloomIt = migrated.find("bloomEnhancement");
		const bool hasLegacyGlobalBloom = legacyBloomIt != migrated.end() && legacyBloomIt->is_object();
		bool globalBloomEnabled = false;
		const auto globalBloomProfile = GetLegacyGlobalBloomProfile(migrated, globalBloomEnabled);
		const auto legacyWaterIt = migrated.find(kLegacyGlobalWaterAppearanceFieldName.data());
		const bool hasLegacyGlobalWater = legacyWaterIt != migrated.end() &&
		                                  SettingsMigrations::HasLegacyUnifiedWaterAppearanceValues(*legacyWaterIt);
		const bool forceLegacyGlobalWater = hasLegacyGlobalWater && GetOptionalBool(*legacyWaterIt, SettingsMigrations::kLegacyWaterAppearanceForceGlobalKey.data(), false);
		const auto globalWaterProfile = hasLegacyGlobalWater ?
		                                    TryGetWaterAppearanceProfile(*legacyWaterIt).value_or(WaterAppearance::Profile{}) :
		                                    WaterAppearance::Profile{};
		const auto existingProfilesIt = migrated.find(kProfilesFieldName.data());
		const bool createdProfilesFromLegacyGlobal =
			(hasLegacyGlobalBloom || hasLegacyGlobalWater) &&
			(existingProfilesIt == migrated.end() || !existingProfilesIt->is_array());
		if (createdProfilesFromLegacyGlobal)
			migrated[std::string(kProfilesFieldName)] = AdaptiveBrightness::Settings{}.profiles;
		if (auto profilesIt = migrated.find(kProfilesFieldName.data()); profilesIt != migrated.end() && profilesIt->is_array()) {
			for (auto& profile : *profilesIt) {
				MigrateLegacyProfileLighting(profile);
				MigrateLegacyProfileBloom(
					profile,
					globalBloomProfile,
					globalBloomEnabled,
					hasLegacyGlobalBloom,
					createdProfilesFromLegacyGlobal && hasLegacyGlobalBloom);
				MigrateLegacyProfileWaterAppearance(
					profile,
					globalWaterProfile,
					hasLegacyGlobalWater,
					forceLegacyGlobalWater || (createdProfilesFromLegacyGlobal && hasLegacyGlobalWater));
			}
		}
		if (auto overridesIt = migrated.find(kLocationOverridesFieldName.data()); overridesIt != migrated.end() && overridesIt->is_array()) {
			for (auto& locationOverride : *overridesIt) {
				if (!locationOverride.is_object())
					continue;
				if (auto profileIt = locationOverride.find("profile"); profileIt != locationOverride.end()) {
					MigrateLegacyProfileLighting(*profileIt);
					MigrateLegacyProfileBloom(*profileIt, globalBloomProfile, globalBloomEnabled, hasLegacyGlobalBloom);
					MigrateLegacyProfileWaterAppearance(*profileIt, globalWaterProfile, hasLegacyGlobalWater, forceLegacyGlobalWater);
				}
			}
		}

		migrated.erase("rendererControlsEnabled");
		migrated.erase("globalLightingEnabled");
		migrated.erase("globalProfileEnabled");
		migrated.erase("lighting");
		migrated.erase("waterWind");
		migrated.erase("bloomEnhancement");
		migrated.erase(kLegacyGlobalWaterAppearanceFieldName.data());
		NormalizeAdaptiveBalanceSettings(migrated);
		return migrated;
	}

	bool NormalizeImportedLocationOverride(AdaptiveBrightness::LocationOverride& a_locationOverride)
	{
		if (a_locationOverride.name.empty())
			a_locationOverride.name = a_locationOverride.key;

		bool changedLookup = false;
		if (a_locationOverride.type != kOverrideTypeLocation &&
			a_locationOverride.type != kOverrideTypeCell &&
			a_locationOverride.type != kOverrideTypeWorldspace &&
			a_locationOverride.type != kOverrideTypeRegion &&
			a_locationOverride.type != kOverrideTypeCity) {
			a_locationOverride.type = kOverrideTypeLocation;
			changedLookup = true;
		}

		ClampProfileSettings(a_locationOverride.profile);
		std::string skyError;
		if (!Presets::LocationSkyLighting::Validate(a_locationOverride.skyLighting, skyError)) {
			logger::warn("[Visuals] Ignoring invalid sky lighting for '{}': {}", a_locationOverride.key, skyError);
			a_locationOverride.skyLighting = json::object();
			changedLookup = true;
		}
		if (!a_locationOverride.skyLighting.empty()) {
			try {
				Presets::SceneFormKey(a_locationOverride.key);
			} catch (const std::exception& error) {
				logger::warn("[Visuals] Ignoring sky lighting with invalid location key: {}", error.what());
				a_locationOverride.skyLighting = json::object();
				changedLookup = true;
			}
		}
		return changedLookup;
	}

	LocationOverrideImportStats ParseLocationOverridesJson(const json& a_json, std::vector<AdaptiveBrightness::LocationOverride>& o_locationOverrides)
	{
		LocationOverrideImportStats stats;
		for (const auto& entry : a_json) {
			try {
				auto migratedEntry = entry;
				if (auto profileIt = migratedEntry.find("profile"); profileIt != migratedEntry.end()) {
					MigrateLegacyProfileLighting(*profileIt);
					MigrateLegacyProfileBloom(*profileIt, Bloom::Profile{}, false, false);
					MigrateLegacyProfileWaterAppearance(*profileIt, WaterAppearance::Profile{}, false);
				}
				auto locationOverride = migratedEntry.get<AdaptiveBrightness::LocationOverride>();
				if (!IsValidFormKey(locationOverride.key)) {
					++stats.skipped;
					continue;
				}

				NormalizeImportedLocationOverride(locationOverride);
				o_locationOverrides.push_back(std::move(locationOverride));
				++stats.imported;
			} catch (const json::exception&) {
				++stats.skipped;
			}
		}

		return stats;
	}

	bool NormalizeLocationOverrideList(std::vector<AdaptiveBrightness::LocationOverride>& a_locationOverrides)
	{
		bool changedLookup = false;

		for (auto it = a_locationOverrides.begin(); it != a_locationOverrides.end();) {
			if (!IsValidFormKey(it->key)) {
				it = a_locationOverrides.erase(it);
				changedLookup = true;
				continue;
			}

			changedLookup = NormalizeImportedLocationOverride(*it) || changedLookup;
			++it;
		}

		if (a_locationOverrides.size() > 1) {
			std::unordered_set<std::string> seenKeys;
			std::vector<AdaptiveBrightness::LocationOverride> dedupedOverrides;
			dedupedOverrides.reserve(a_locationOverrides.size());

			for (auto it = a_locationOverrides.rbegin(); it != a_locationOverrides.rend(); ++it) {
				if (seenKeys.insert(it->key).second)
					dedupedOverrides.push_back(*it);
				else
					changedLookup = true;
			}

			if (changedLookup) {
				std::reverse(dedupedOverrides.begin(), dedupedOverrides.end());
				a_locationOverrides = std::move(dedupedOverrides);
			}
		}

		return changedLookup;
	}

	const json* FindBasePresetJson(const json& a_json)
	{
		if (!a_json.is_object())
			return nullptr;

		if (auto it = a_json.find(kProfilesFieldName.data()); it != a_json.end() && it->is_array())
			return &a_json;

		if (auto it = a_json.find("settings"); it != a_json.end() && it->is_object()) {
			if (auto profilesIt = it->find(kProfilesFieldName.data()); profilesIt != it->end() && profilesIt->is_array())
				return &*it;
		}

		for (const auto* featureName : { AdaptiveBrightness::kFeatureName.data(), AdaptiveBrightness::kFeatureShortName.data(), SettingsMigrations::kLegacyAdaptiveBalanceSettingsName.data(), SettingsMigrations::kLegacyAdaptiveBrightnessSettingsName.data(), "AdaptiveBalance" }) {
			if (auto it = a_json.find(featureName); it != a_json.end() && it->is_object()) {
				if (auto profilesIt = it->find(kProfilesFieldName.data()); profilesIt != it->end() && profilesIt->is_array())
					return &*it;
			}
		}

		return nullptr;
	}

	bool ApplyBasePresetJson(const json& a_json, AdaptiveBrightness::Settings& a_settings, std::string& o_status)
	{
		const auto* presetJson = FindBasePresetJson(a_json);
		if (!presetJson) {
			o_status = "Import failed: no profile data was found.";
			return false;
		}

		try {
			const auto migratedPreset = MigrateLegacyProfileSettings(*presetJson);
			auto importedSettings = a_settings;
			auto importedProfiles = migratedPreset.at(kProfilesFieldName.data()).get<std::array<AdaptiveBrightness::ProfileSettings, AdaptiveBrightness::kProfileCount>>();

			if (const auto it = migratedPreset.find("globalProfile"); it != migratedPreset.end() && it->is_object())
				importedSettings.globalProfile = it->get<AdaptiveBrightness::ProfileSettings>();

			if (const auto it = migratedPreset.find("depthOfField"); it != migratedPreset.end())
				importedSettings.depthOfField = it->get<AdaptiveBalanceDepthOfField::Settings>();

			importedSettings.useAmbientEffectLighting = GetOptionalBool(migratedPreset, "useAmbientEffectLighting", false);
			importedSettings.bloomEnabled = GetOptionalBool(migratedPreset, "bloomEnabled", true);
			importedSettings.godrayFinalBrightness = GetOptionalFloat(migratedPreset, "godrayFinalBrightness", AdaptiveBalanceGodray::kDefault);
			if (const auto it = migratedPreset.find("godrays"); it != migratedPreset.end())
				importedSettings.godrays = it->get<AdaptiveBalanceGodray::Profiles>();

			importedSettings.volumetricClarity = GetOptionalFloat(migratedPreset, "volumetricClarity", AdaptiveBalanceGodray::kClarityDefault);
			importedSettings.moonReflectionStrength = GetOptionalFloat(migratedPreset, "moonReflectionStrength", AdaptiveBrightness::kMoonReflectionStrengthDefault);
			importedSettings.dayStartHour = GetOptionalFloat(migratedPreset, "dayStartHour", importedSettings.dayStartHour);
			importedSettings.nightStartHour = GetOptionalFloat(migratedPreset, "nightStartHour", importedSettings.nightStartHour);
			importedSettings.transitionHours = GetOptionalFloat(migratedPreset, "transitionHours", importedSettings.transitionHours);
			importedSettings.profiles = std::move(importedProfiles);
			NormalizeBaseSettings(importedSettings);
			a_settings = std::move(importedSettings);
			return true;
		} catch (const json::exception& e) {
			o_status = std::format("Import failed: invalid profile data ({})", e.what());
			return false;
		}
	}

	const json* FindLocationOverridesJson(const json& a_json)
	{
		if (a_json.is_array())
			return &a_json;

		if (!a_json.is_object())
			return nullptr;

		if (auto it = a_json.find(kLocationOverridesFieldName.data()); it != a_json.end())
			return &*it;

		for (const auto* featureName : { AdaptiveBrightness::kFeatureName.data(), AdaptiveBrightness::kFeatureShortName.data(), SettingsMigrations::kLegacyAdaptiveBalanceSettingsName.data(), SettingsMigrations::kLegacyAdaptiveBrightnessSettingsName.data(), "AdaptiveBalance" }) {
			if (auto it = a_json.find(featureName); it != a_json.end() && it->is_object()) {
				if (auto overridesIt = it->find(kLocationOverridesFieldName.data()); overridesIt != it->end())
					return &*overridesIt;
			}
		}

		return nullptr;
	}

	std::string GetFormDisplayName(const RE::TESForm* a_form)
	{
		if (!a_form)
			return "";

		const auto* name = a_form->GetName();
		if (name && name[0] != '\0')
			return name;

		auto editorID = Util::GetFormEditorID(a_form);
		if (!editorID.empty())
			return editorID;

		return Util::GetFormFileKey(a_form);
	}

	std::string GetCellCocCode(const RE::TESObjectCELL* a_cell)
	{
		if (!a_cell)
			return "";

		return Util::GetFormEditorID(a_cell);
	}

	const char* GetCocLabel(const std::string& a_cocCode)
	{
		return a_cocCode.empty() ? "-" : a_cocCode.c_str();
	}

	const char* GetCellEditorIDError(std::string_view a_editorID)
	{
		if (a_editorID.empty())
			return "No cell EditorID was saved for this override.";
		if (!std::ranges::all_of(a_editorID, [](unsigned char character) {
				return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
			           (character >= '0' && character <= '9') || character == '_';
			}))
			return "The saved cell EditorID contains invalid characters.";
		return nullptr;
	}

	const char* GetCellTeleportRuntimeError()
	{
		if (Util::IsRuntimeToggleBlocked(globals::state) || globals::state->IsWorldLoadTransitionActive())
			return "Finish saving or loading the game before teleporting.";
		const auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !player->GetParentCell() || !globals::game::ui ||
			globals::state->IsMainOrLoadingMenuOpen(globals::game::ui))
			return "Load a game and finish loading before teleporting.";
		if (PerformanceTuningRenderer::HasActiveMeasurements())
			return "Finish or cancel the performance measurement before teleporting.";
		if (!SKSE::GetTaskInterface() || globals::game::ui->menuStack.empty())
			return "The game's console command queue is unavailable.";
		return nullptr;
	}

	void DrawTableWrappedText(const char* a_text)
	{
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
		ImGui::TextUnformatted(a_text);
		ImGui::PopTextWrapPos();
	}

	int CompareString(const std::string& a_lhs, const std::string& a_rhs)
	{
		if (a_lhs == a_rhs)
			return 0;

		return a_lhs < a_rhs ? -1 : 1;
	}

	const RE::TESObjectCELL* GetCurrentPlayerCell(const RE::PlayerCharacter* a_player)
	{
		return a_player ? a_player->GetParentCell() : nullptr;
	}

	const RE::TESWorldSpace* GetLocationWorldspace(const RE::BGSLocation* a_location)
	{
		std::size_t depth = 0;
		for (auto* current = a_location; current && depth < kMaxOverrideHierarchyDepth; current = current->parentLoc, ++depth) {
			const auto marker = current->worldLocMarker.get();
			if (marker) {
				if (const auto* worldspace = marker->GetWorldspace())
					return worldspace;
			}
		}

		return nullptr;
	}

	const RE::BGSLocation* GetNearestLocationWithKeyword(
		const RE::BGSLocation* a_location,
		std::initializer_list<std::string_view> a_keywords)
	{
		std::size_t depth = 0;
		for (auto* current = a_location; current && depth < kMaxOverrideHierarchyDepth; current = current->parentLoc, ++depth) {
			for (const auto keyword : a_keywords) {
				if (current->HasKeywordString(keyword))
					return current;
			}
		}

		return nullptr;
	}

	const RE::BGSLocation* FindLocationInHierarchy(const RE::BGSLocation* a_location, const std::string& a_key)
	{
		std::size_t depth = 0;
		for (auto* current = a_location; current && depth < kMaxOverrideHierarchyDepth; current = current->parentLoc, ++depth) {
			if (Util::GetFormFileKey(current) == a_key)
				return current;
		}

		return nullptr;
	}

	CurrentLocationForms GetCurrentLocationForms()
	{
		const auto* player = RE::PlayerCharacter::GetSingleton();
		const auto* cell = GetCurrentPlayerCell(player);
		if (!cell)
			return {};

		auto* location = player->GetCurrentLocation();
		if (!location)
			location = cell->GetLocation();

		// Interior cells do not expose the exterior runtime-data member. Resolve
		// their containing worldspace through location metadata instead.
		const auto* worldspace = cell->IsExteriorCell() ? cell->GetRuntimeData().worldSpace : nullptr;
		if (!worldspace)
			worldspace = GetLocationWorldspace(location);
		if (!worldspace) {
			const auto* tes = RE::TES::GetSingleton();
			if (tes && tes->interiorCell == cell)
				worldspace = tes->GetRuntimeData2().worldSpace;
		}

		return {
			.worldspace = worldspace,
			.location = location,
			.cell = cell,
		};
	}

	bool LocationHasAnyKeyword(const RE::BGSLocation* a_location, std::initializer_list<std::string_view> a_keywords)
	{
		return GetNearestLocationWithKeyword(a_location, a_keywords) != nullptr;
	}
}

void AdaptiveBrightness::DrawSettingsHeaderControls()
{
	if (settings.enabled) {
		const auto contextLabel = GetContextLabel();
		ImGui::TextWrapped("%s", contextLabel.c_str());
	}
}

void AdaptiveBrightness::DrawSettings()
{
	const auto contextSectionToSelect = SyncContextSection();
	// Keep exchange navigation stable while the player crosses contextual boundaries.
	if (MenuUI::SettingsPage::Selected("AdaptiveBrightness") != "presets") {
		if (contextSectionToSelect == ContextSection::Profiles)
			MenuUI::SettingsPage::Select("AdaptiveBrightness", "profiles");
		else if (contextSectionToSelect == ContextSection::Locations)
			MenuUI::SettingsPage::Select("AdaptiveBrightness", "locations");
	}

	MenuUI::SettingsPage page("AdaptiveBrightness", {
														{ "global", "Global", "Start with shared lighting, colour, bloom, water and depth of field.", "Shared appearance and depth of field", true, true, "Build the shared look", nullptr, nullptr, true, true, nullptr, "profiles" },
														{ "profiles", "Profiles", "Refine the shared look for time and location types.", "Time and location profiles", true, true, nullptr },
														{ "weather", "Weather", "Refine the outdoor look by weather category or individual weather.", "Blended weather adjustments", true, true, nullptr },
														{ "locations", "Locations", "Add precise changes for individual places.", "Exact places and cells", true, true, "Refine local changes" },
														{ "presets", "Presets", "Select, import or export a complete Visuals profile.", "Complete appearance profiles", true, true, nullptr },
													});

	if (page.Is("global")) {
		DrawGlobalSettings(true);
	}

	if (page.Is("profiles")) {
		MenuUI::SectionHeading("Time and location profiles", "Context profiles are ordered Worldspace > Location > City. Use Locations for exact places and cells.");

		ImGui::BeginDisabled(!settings.enabled);
		DrawExteriorTimeSettings();
		ImGui::EndDisabled();

		const auto profileTabToSelect = SyncSelectedProfileTabToContext();
		const auto contextScopeToSelect = profileTabToSelect ?
		                                      GetCurrentContextOverrideScope(GetActiveLocationOverride()) :
		                                      std::nullopt;
		constexpr int profileCount = static_cast<int>(std::size(kProfileOrder));
		std::vector<const char*> profileNames;
		for (auto profile : kProfileOrder)
			profileNames.push_back(GetProfileName(profile));
		for (auto scope : kContextProfileOrder)
			profileNames.push_back(GetContextScopeTabLabel(scope));
		const auto selectionId = ImGui::GetID("AdaptiveBalanceProfile");
		auto* storage = ImGui::GetStateStorage();
		int selected = std::clamp(storage->GetInt(selectionId), 0, static_cast<int>(profileNames.size()) - 1);
		if (contextScopeToSelect) {
			for (int i = 0; i < static_cast<int>(std::size(kContextProfileOrder)); ++i)
				if (kContextProfileOrder[i] == *contextScopeToSelect)
					selected = profileCount + i;
		} else if (profileTabToSelect) {
			for (int i = 0; i < profileCount; ++i)
				if (kProfileOrder[i] == *profileTabToSelect)
					selected = i;
		}
		Util::Widgets::Combo("Profile", &selected, profileNames.data(), static_cast<int>(profileNames.size()));
		storage->SetInt(selectionId, selected);
		if (selected < profileCount)
			DrawProfile(kProfileOrder[selected], settings.enabled);
		else
			DrawCurrentContextProfileControls(kContextProfileOrder[selected - profileCount], true, settings.enabled);
	}

	if (page.Is("weather"))
		MenuUI::DrawVisualsWeather();

	if (page.Is("locations")) {
		DrawLocationOverrides(false, true, settings.enabled);
	}

	if (page.Is("presets"))
		DrawPresets();
}

void AdaptiveBrightness::DrawProfileLayerStatus(const ProfileSettings& a_profile, bool a_globalLayer) const
{
	if (a_globalLayer) {
		ImGui::TextWrapped("Editing: Global");
		Util::AddTooltip("Base values shared by time, location and weather profiles.");
		return;
	}

	const auto& locations = GetActiveLocationLayers();
	const LocationOverride* replacement = nullptr;
	for (const auto* layer : locations)
		if (layer && !layer->layered)
			replacement = layer;

	const auto active = GetActiveProfileBlend();
	for (const auto profile : kProfileOrder) {
		const auto* values = &settings.profiles[ProfileIndex(profile)];
		if (&a_profile != values)
			continue;
		ImGui::TextWrapped("Editing: %s", GetProfileName(profile));
		if (!IsRuntimeEnabled()) {
			ImGui::TextWrapped("Not applied: Visuals is inactive.");
		} else if (replacement) {
			ImGui::TextWrapped("Replaced here by: %s", replacement->name.c_str());
		} else {
			const float weight = (active.from == values ? 1.0f - active.factor : 0.0f) +
			                     (active.to == values ? active.factor : 0.0f);
			if (weight > 0.0f)
				ImGui::TextWrapped("Active here: %.0f%%", weight * 100.0f);
			else
				ImGui::TextWrapped("Inactive here");
		}
		return;
	}

	const bool editingCopy = locationOverrideEditProfile && &a_profile == &*locationOverrideEditProfile;
	for (const auto& location : settings.locationOverrides) {
		if (&a_profile != &location.profile && !(editingCopy && locationOverrideEditKey == location.key))
			continue;
		ImGui::TextWrapped("Editing: %s%s", location.name.c_str(), editingCopy ? " (unsaved working copy)" : "");
		const auto position = std::ranges::find(locations, &location);
		if (!IsRuntimeEnabled())
			ImGui::TextWrapped("Not applied: Visuals is inactive.");
		else if (position == locations.end())
			ImGui::TextWrapped("Inactive here");
		else if (replacement && position < std::ranges::find(locations, replacement))
			ImGui::TextWrapped("Replaced here by: %s", replacement->name.c_str());
		else
			ImGui::TextWrapped("Saved layer: active here");
		Util::AddTooltip(editingCopy ? "Save Profile applies your working copy. Until then, the saved values remain in use." : "Shows whether this saved layer is applied in the current scene.");
		return;
	}
	ImGui::TextWrapped("Editing: profile values");
}

void AdaptiveBrightness::DrawProfileControls(
	ProfileSettings& a_profile,
	const char* a_tabBarID,
	bool a_showAdvancedControls,
	bool a_globalLayer,
	bool a_allowEdits,
	bool a_locationLayer)
{
	ImGui::PushID(a_tabBarID);
	const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
	auto* storage = ImGui::GetStateStorage();
	const auto selectionId = ImGui::GetID("AdjustmentGroup");
	int selected = std::clamp(storage->GetInt(selectionId), 0, a_globalLayer ? 6 : a_locationLayer ? 4 :
																									 3);
	const char* groups[] = { "Lighting", "Colour", "Bloom", "Water", "Grass Placement", "Depth of field", "Godrays" };
	if (MenuUI::NavigationChoice("Adjust", &selected, groups, a_globalLayer ? 7 : a_locationLayer ? 5 :
																									4))
		storage->SetInt(selectionId, selected);
	const auto disabled = Util::DisableGuard(!a_allowEdits);
	DrawProfileLayerStatus(a_profile, a_globalLayer);
	switch (selected) {
	case 0:
		DrawLightingSettings(a_profile, a_showAdvancedControls, a_globalLayer);
		break;
	case 1:
		DrawColorSettings(a_profile);
		if (a_globalLayer) {
			auto& tint = settings.imageSpaceTint;
			MenuUI::SectionHeading("Image-space tint", "Override Skyrim's image-space tint colour and amount across all weathers and interiors. Turn this off to use the original tint. Zero amount removes tinting.");
			Util::Widgets::Checkbox("Override Tint", &tint.enabled);
			const auto tintDisabled = Util::DisableGuard(!tint.enabled);
			Util::Widgets::SliderFloat("Tint Amount", &tint.amount, ImageSpaceTint::kMinimum, ImageSpaceTint::kMaximum, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::Widgets::ColorEdit3("Tint Colour", tint.color.data());
			ImageSpaceTint::Sanitize(tint);
		}
		break;
	case 2:
		DrawBloomSettings(a_profile, a_showAdvancedControls, a_globalLayer);
		break;
	case 3:
		DrawWaterSettings(a_profile, a_showAdvancedControls, a_globalLayer);
		break;
	case 4:
		DrawGrassPlacementSettings(a_profile.grassPlacement);
		break;
	case 5:
		AdaptiveBalanceDepthOfField::DrawSettings();
		break;
	case 6:
		DrawGodraySettings();
		break;
	}
}

void AdaptiveBrightness::DrawGodraySettings()
{
	MenuUI::SectionHeading("Light shafts", "Base settings for exterior and interior light shafts, combined with active Lighting profiles. Requires existing volumetric light and scene depth. Visuals off bypasses these settings.");
	Util::Widgets::SliderFloat("Atmospheric Clarity", &settings.volumetricClarity,
		AdaptiveBalanceGodray::kClarityMin, AdaptiveBalanceGodray::kClarityMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("Removes broad haze while retaining distinct light shafts. 0 keeps haze; 1 removes the separated haze. Broad, uniform beams may also fade. Distance Fog Opacity is separate.");

	MenuUI::DetailGrid grid("GodrayProfiles", 2, ImGui::GetFontSize() * 32);
	const Util::Widgets::ControlLayout controls(true);
	const auto drawProfile = [&](const char* label, VolumetricLightingTuning::Profile& profile) {
		grid.Next();
		MenuUI::SectionHeading(label);
		ImGui::PushID(label);
		const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
		for (const auto& field : VolumetricLightingTuning::kProfileFields) {
			Util::Widgets::SliderFloat(field.label, &(profile.*field.member), 0.0f, field.maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip(field.tooltip);
		}
		profile = VolumetricLightingTuning::SanitizeProfile(profile);
	};
	drawProfile("Exterior Godrays", settings.godrays.exterior);
	drawProfile("Interior Godrays", settings.godrays.interior);
}

void AdaptiveBrightness::DrawGlobalSettings(bool a_showAdvancedControls)
{
	ClampProfileSettings(settings.globalProfile);
	DrawProfileControls(
		settings.globalProfile,
		"##AdaptiveBalanceGlobalSettings",
		a_showAdvancedControls,
		true,
		settings.enabled);
	ClampProfileSettings(settings.globalProfile);
}

void AdaptiveBrightness::DrawPerformanceSettings(bool a_advanced)
{
	DrawSettingsHeaderControls();
	DrawGlobalSettings(a_advanced);
}

json AdaptiveBrightness::CapturePerformanceSettingsState() const
{
	return {
		{ "enabled", settings.enabled },
		{ "useAmbientEffectLighting", settings.useAmbientEffectLighting },
		{ "bloomEnabled", settings.bloomEnabled },
		{ "godrayFinalBrightness", settings.godrayFinalBrightness },
		{ "volumetricClarity", settings.volumetricClarity },
		{ "godrays", settings.godrays },
		{ "moonReflectionStrength", settings.moonReflectionStrength },
		{ "globalProfile", settings.globalProfile },
		{ "depthOfField", settings.depthOfField }
	};
}

void AdaptiveBrightness::RestorePerformanceCostMeasurementState(const json& a_state)
{
	if (!a_state.is_boolean())
		return;
	const bool enabled = a_state.get<bool>();
	SetEnabled(enabled);
	SetPerformanceCostMeasurementEnabled(enabled);
}

void AdaptiveBrightness::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	if (performanceCostMeasurementEnabled == a_enabled)
		return;
	performanceCostMeasurementEnabled = a_enabled;
	ResetWaterWindSmoothing();
	SyncLocationSkyLighting();
}

void AdaptiveBrightness::LoadSettings(json& o_json)
{
	settings = MigrateLegacyProfileSettings(o_json);
	NormalizeBaseSettings(settings);
	ClearLocationOverrideSelection();
	InvalidateProfileTabSync();
	NormalizeLocationOverrides();
	MarkLocationOverrideLookupDirty();
	ResetWaterWindSmoothing();
}

void AdaptiveBrightness::SaveSettings(json& o_json)
{
	NormalizeBaseSettings(settings);
	NormalizeLocationOverrides();
	o_json = settings;
}

void AdaptiveBrightness::RestoreDefaultSettings()
{
	settings = {};
	weatherProfile = ProfileSettings::WeatherDefaults();
	NormalizeBaseSettings(settings);
	ClearLocationOverrideSelection();
	InvalidateProfileTabSync();
	MarkLocationOverrideLookupDirty();
	ResetWaterWindSmoothing();
}

void AdaptiveBrightness::RegisterWeatherVariables()
{
	weatherProfile = ProfileSettings::WeatherDefaults();
	auto* registry = WeatherVariables::GlobalWeatherRegistry::GetSingleton()->GetOrCreateFeatureRegistry(GetShortName());
	const auto registerFloat = [&](const char* name, const char* label, float& value, float minimum, float maximum) {
		registry->RegisterVariable(std::make_shared<WeatherVariables::FloatVariable>(
			name, label, "Exterior weather adjustment applied after time and location profiles; unset values are neutral.",
			&value, value, minimum, maximum));
	};
	registerFloat("brightness", "Scene Brightness", weatherProfile.brightness, kBrightnessMin, kBrightnessMax);
	registerFloat("contrast", "Contrast", weatherProfile.contrast, kContrastMin, kContrastMax);
	registerFloat("saturation", "Saturation", weatherProfile.saturation, 0.0f, kSaturationMax);
	registerFloat("skyBrightnessMult", "Sky Brightness", weatherProfile.skyBrightnessMult, 0.0f, kGlobalSkyBrightnessMax);
	registerFloat("skySaturation", "Sky Saturation", weatherProfile.skySaturation, 0.0f, kSkySaturationMax);
	registerFloat("cloudBrightnessMult", "Cloud Brightness", weatherProfile.cloudBrightnessMult, 0.0f, kGlobalSkyBrightnessMax);
	registerFloat("cloudSaturation", "Cloud Saturation", weatherProfile.cloudSaturation, 0.0f, kSkySaturationMax);
	registerFloat("fogIntensity", "Vanilla Fog Intensity", weatherProfile.fogIntensity, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("sunGlareIntensity", "Sun Glare Intensity", weatherProfile.sunGlareIntensity, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("effectBrightness", "Effect Brightness", weatherProfile.effectBrightness, 0.0f, kGlobalSkyBrightnessMax);
	registerFloat("skyStaticBrightness", "Sky Static Brightness", weatherProfile.skyStaticBrightness, 0.0f, kGlobalSkyBrightnessMax);
	registerFloat("skyStaticTransparency", "Sky Static Transparency", weatherProfile.skyStaticTransparency, 0.0f, 1.0f);
	registerFloat("directionalLightMult", "Directional Light", weatherProfile.directionalLightMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("pointLightMult", "Point Lights", weatherProfile.pointLightMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("pointLightSaturation", "Point Light Saturation", weatherProfile.pointLightSaturation, 0.0f, kSaturationMax);
	registerFloat("pointLightCurve", "Point Light Colour Curve", weatherProfile.pointLightCurve, kPointLightCurveMin, kPointLightCurveMax);
	registerFloat("fireIntensity", "Fire Intensity", weatherProfile.fireIntensity, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("fireSaturation", "Fire Saturation", weatherProfile.fireSaturation, 0.0f, kSaturationMax);
	registerFloat("fireCurve", "Fire Brightness Curve", weatherProfile.fireCurve, kFireCurveMin, kFireCurveMax);
	registerFloat("linearPointLightMult", "Linear Point Lights", weatherProfile.linearPointLightMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("spotlightMult", "Spotlights", weatherProfile.spotlightMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("linearSpotlightMult", "Linear Spotlights", weatherProfile.linearSpotlightMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("omnidirectionalBulbMult", "Omnidirectional Bulbs", weatherProfile.omnidirectionalBulbMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("linearOmnidirectionalBulbMult", "Linear Omnidirectional Bulbs", weatherProfile.linearOmnidirectionalBulbMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("ambientMult", "Ambient", weatherProfile.ambientMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("emitColorMult", "Emissive", weatherProfile.emitColorMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("glowmapMult", "Glowmaps", weatherProfile.glowmapMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("effectLightingMult", "Effects", weatherProfile.effectLightingMult, 0.0f, kGlobalLightingMultiplierMax);
	registerFloat("skyGammaOffset", "Sky Gamma Offset", weatherProfile.skyGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	registerFloat("cloudGammaOffset", "Cloud Gamma Offset", weatherProfile.cloudGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	registerFloat("fogGammaOffset", "Fog Gamma Offset", weatherProfile.fogGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	registerFloat("fogAlphaGammaOffset", "Fog Transparency Gamma Offset", weatherProfile.fogAlphaGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	registerFloat("waterGammaOffset", "Water Gamma Offset", weatherProfile.waterGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	registerFloat("vlGammaOffset", "Volumetric Lighting Gamma Offset", weatherProfile.vlGammaOffset, kGammaOffsetMin, kGammaOffsetMax);
	for (const auto& field : AdaptiveBalanceAppearance::kScalars) {
		const auto name = std::string("appearance.") + field.name;
		registerFloat(name.c_str(), field.label, weatherProfile.appearance.*field.member, field.minimum, field.maximum);
	}
	for (const auto& field : AdaptiveBalanceAppearance::kTints) {
		const auto name = std::string("appearance.") + field.name;
		auto& value = weatherProfile.appearance.*field.member;
		registry->RegisterVariable(std::make_shared<WeatherVariables::Float3Variable>(
			name, field.label, "Exterior weather colour adjustment; white is neutral.", &value, value, 0.0f, field.maximum));
	}
	registerFloat("bloom.EnhancementIntensity", "Bloom Enhancement", weatherProfile.bloom.EnhancementIntensity, 0.0f, Bloom::kEnhancementIntensityMax);
	registerFloat("bloom.HaloRadius", "Bloom Halo Radius", weatherProfile.bloom.HaloRadius, 0.0f, Bloom::kHaloRadiusMax);
	registerFloat("bloom.HaloSpread", "Bloom Halo Spread", weatherProfile.bloom.HaloSpread, 0.0f, 1.0f);
	registerFloat("bloom.BloomSaturation", "Bloom Saturation", weatherProfile.bloom.BloomSaturation, 0.0f, Bloom::kBloomSaturationMax);
	registerFloat("bloom.CompressionThreshold", "Bloom Compression Threshold", weatherProfile.bloom.CompressionThreshold, 0.0f, Bloom::kCompressionCeilingMax);
	registerFloat("bloom.CompressionCeiling", "Bloom Compression Ceiling", weatherProfile.bloom.CompressionCeiling, 0.0f, Bloom::kCompressionCeilingMax);
	registry->RegisterVariable(std::make_shared<WeatherVariables::Float3Variable>(
		"bloom.BloomTint", "Bloom Tint", "Relative to the neutral bloom tint; unset preserves the active profiles.",
		&weatherProfile.bloom.BloomTint, weatherProfile.bloom.BloomTint, 0.0f, 1.0f));
	registerFloat("water.WaterBrightness", "Water Brightness", weatherProfile.water.WaterBrightness, WaterAppearance::kWaterBrightnessMin, WaterAppearance::kWaterBrightnessMax);
	registerFloat("water.GlobalReflectionAmount", "Water Reflection Amount", weatherProfile.water.GlobalReflectionAmount, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.RefractionAmount", "Water Refraction Amount", weatherProfile.water.RefractionAmount, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.SunSpecularMultiplier", "Water Sun Specular", weatherProfile.water.SunSpecularMultiplier, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterSunSpecularMax);
	registerFloat("water.WaveAmplitude", "Water Wave Amplitude", weatherProfile.water.WaveAmplitude, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.FresnelMin", "Water Fresnel Minimum", weatherProfile.water.FresnelMin, WaterAppearance::kWaterFresnelMin, WaterAppearance::kWaterFresnelMax);
	registerFloat("water.FresnelMax", "Water Fresnel Maximum", weatherProfile.water.FresnelMax, WaterAppearance::kWaterFresnelMin, WaterAppearance::kWaterFresnelMax);
	registerFloat("water.Muddiness", "Water Muddiness", weatherProfile.water.Muddiness, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.CausticsStrength", "Water Caustics Strength", weatherProfile.water.CausticsStrength, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.CausticsTiling", "Water Caustics Tiling", weatherProfile.water.CausticsTiling, WaterAppearance::kCausticsTilingMin, WaterAppearance::kCausticsTilingMax);
	registerFloat("water.CausticsSpeed", "Water Caustics Speed", weatherProfile.water.CausticsSpeed, WaterAppearance::kWaterAmountMin, WaterAppearance::kCausticsSpeedMax);
	registerFloat("water.CausticsDispersion", "Water Caustics Colour Dispersion", weatherProfile.water.CausticsDispersion, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	registerFloat("water.ParallaxStrength", "Water Parallax Strength", weatherProfile.water.ParallaxStrength, WaterAppearance::kWaterAmountMin, WaterAppearance::kWaterAmountMax);
	RegisterWeatherColorReaders(*registry);
}

void AdaptiveBrightness::ClearShaderCache()
{
	UnderwaterDepthOfField::ClearShaderCache();
}

void AdaptiveBrightness::SetupResources()
{
	vanillaPointLightCB = new ConstantBuffer(
		ConstantBufferDesc<VanillaPointLightData>(),
		"AdaptiveBalance::VanillaPointLightData");
}

const char* AdaptiveBrightness::GetProfileName(Profile a_profile)
{
	return kProfileNames[ProfileIndex(a_profile)];
}

std::optional<AdaptiveBrightness::Profile> AdaptiveBrightness::SyncSelectedProfileTabToContext()
{
	if (!GetCurrentPlayerCell(RE::PlayerCharacter::GetSingleton())) {
		profileTabSyncState = {};
		return std::nullopt;
	}

	const auto currentProfile = GetCurrentProfileForUI();
	std::string currentProfileTabSyncKey = std::to_string(static_cast<uint32_t>(currentProfile));
	const auto* activeOverride = GetActiveLocationOverride();
	if (activeOverride) {
		currentProfileTabSyncKey += ':';
		currentProfileTabSyncKey += activeOverride->key;
		currentProfileTabSyncKey += ':';
		currentProfileTabSyncKey += activeOverride->type;
	}
	const auto* worldspaceOverride = GetActiveWorldspaceOverride();
	if (worldspaceOverride && (!activeOverride || worldspaceOverride->key != activeOverride->key)) {
		currentProfileTabSyncKey += ":worldspace:";
		currentProfileTabSyncKey += worldspaceOverride->key;
	}
	const auto forms = GetCurrentLocationForms();
	if (forms.worldspace) {
		const auto currentWorldspaceKey = Util::GetFormFileKey(forms.worldspace);
		if (IsValidFormKey(currentWorldspaceKey)) {
			currentProfileTabSyncKey += ":current-worldspace:";
			currentProfileTabSyncKey += currentWorldspaceKey;
		}
	}

	auto& syncState = profileTabSyncState;
	const int currentFrame = ImGui::GetFrameCount();
	const bool profileTabsWereVisible =
		syncState.lastDrawFrame >= 0 &&
		(currentFrame == syncState.lastDrawFrame || currentFrame == syncState.lastDrawFrame + 1);
	syncState.lastDrawFrame = currentFrame;

	if (profileTabsWereVisible && syncState.initialized && syncState.key == currentProfileTabSyncKey)
		return std::nullopt;

	syncState.key = std::move(currentProfileTabSyncKey);
	syncState.initialized = true;
	return currentProfile;
}

std::optional<AdaptiveBrightness::ContextSection> AdaptiveBrightness::SyncContextSection()
{
	const auto* activeOverride = GetActiveLocationOverride();
	const auto contextScope = GetCurrentContextOverrideScope(activeOverride);
	std::string currentKey = "base";
	if (activeOverride) {
		currentKey = std::format(
			"override:{}:{}:{}",
			activeOverride->key,
			activeOverride->type,
			contextScope ? ContextScopeIndex(*contextScope) : ContextScopeIndex(ContextProfileScope::Count));
	}
	const int currentFrame = ImGui::GetFrameCount();
	const bool sectionsWereVisible =
		contextSectionLastDrawFrame >= 0 &&
		(currentFrame == contextSectionLastDrawFrame || currentFrame == contextSectionLastDrawFrame + 1);
	contextSectionLastDrawFrame = currentFrame;

	if (sectionsWereVisible && contextSectionSyncInitialized && contextSectionSyncKey == currentKey)
		return std::nullopt;

	contextSectionSyncKey = currentKey;
	contextSectionSyncInitialized = true;
	if (activeOverride) {
		selectedLocationOverrideKey = activeOverride->key;
		return contextScope ? ContextSection::Profiles : ContextSection::Locations;
	}

	return std::nullopt;
}

void AdaptiveBrightness::DrawExteriorTimeSettings()
{
	MenuUI::SectionHeading("Exterior Schedule");
	Util::Widgets::SliderFloat("Day Blend Start", &settings.dayStartHour, 0.0f, 24.0f, "%.1f h");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Hour when the Exterior Day profile starts blending in.");
	}

	Util::Widgets::SliderFloat("Night Blend Start", &settings.nightStartHour, 0.0f, 24.0f, "%.1f h");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Hour when the Exterior Night profile starts blending in.");
	}

	Util::Widgets::SliderFloat("Blend Duration", &settings.transitionHours, 0.0f, 4.0f, "%.1f h");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Hours used to blend between Exterior Day and Exterior Night.");
	}

	NormalizeExteriorTimeSettings(settings);
}

void AdaptiveBrightness::DrawProfile(Profile a_profile, bool a_allowEdits)
{
	auto& profile = settings.profiles[ProfileIndex(a_profile)];

	ImGui::PushID(static_cast<int>(ProfileIndex(a_profile)));
	DrawProfileSettings(profile, "Profile Values", true, a_allowEdits);
	ImGui::PopID();
}

void AdaptiveBrightness::DrawLocationOverrideProfileEditor(
	LocationOverride& a_locationOverride,
	const char* a_sectionTitle,
	bool a_showAdvancedControls,
	bool a_allowEdits,
	const char* a_saveLabel,
	bool a_closeWhenFinished)
{
	ImGui::PushID(a_locationOverride.key.c_str());
	const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
	ImGui::TextDisabled("%s", a_locationOverride.layered ? "Adjustment layer" : "Legacy profile");
	Util::AddTooltip(
		a_locationOverride.layered ?
			"Adjustment layer: applied after broader location layers." :
			"Legacy profile: replaces broader contextual layers to preserve its saved appearance.");
	if (a_allowEdits) {
		if (auto* editProfile = GetLocationOverrideEditProfile(a_locationOverride)) {
			DrawProfileSettings(*editProfile, a_sectionTitle, a_showAdvancedControls, true, true);
			DrawLocationSkyLighting(locationOverrideEditSkyLighting, true);

			const bool saveEdit = ImGui::Button(a_saveLabel);
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text("Apply these profile values to the current settings. Use the main Save button to persist them.");
			ImGui::SameLine();
			const bool cancelEdit = ImGui::Button("Cancel");
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text("Discard unsaved edits to this profile.");

			if (saveEdit) {
				a_locationOverride.profile = *editProfile;
				a_locationOverride.skyLighting = locationOverrideEditSkyLighting;
				SyncLocationSkyLighting();
				NotifyGrassPlacementChanged();
			}
			if (saveEdit || cancelEdit) {
				if (a_closeWhenFinished)
					ClearLocationOverrideSelection();
				else
					ResetLocationOverrideEdit();
			}
		}
	} else {
		auto viewProfile = a_locationOverride.profile;
		DrawProfileSettings(viewProfile, a_sectionTitle, a_showAdvancedControls, false, true);
		auto skyLighting = a_locationOverride.skyLighting;
		DrawLocationSkyLighting(skyLighting, false);
		if (a_closeWhenFinished && ImGui::Button("Close"))
			ClearLocationOverrideSelection();
	}
}

void AdaptiveBrightness::DrawCurrentContextProfileControls(
	ContextProfileScope a_scope, bool a_showAdvancedControls, bool a_allowEdits)
{
	ImGui::PushID(static_cast<int>(a_scope));
	const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });

	const auto targets = GetCurrentLocationOverrideTargets();
	const auto* target = GetContextTarget(targets, a_scope);
	if (!target) {
		ImGui::TextDisabled("The current cell has no associated %s scope.", GetContextScopeName(a_scope));
		Util::AddTooltip("This profile stays visible during cell loading and when its scope is absent from the current location hierarchy.");
		return;
	}

	ImGui::TextWrapped("Current %s: %s", GetContextScopeName(a_scope), target->name.c_str());
	Util::AddTooltip(GetContextScopeDescription(a_scope));
	ImGui::TextDisabled("%s form %s", target->type.c_str(), target->key.c_str());

	auto* contextProfile = FindLocationOverride(target->key);
	const auto* inheritedProfile = contextProfile ? nullptr : GetInheritedLocationOverride(*target);

	if (!contextProfile) {
		ImGui::TextWrapped("Inherited profile: %s", inheritedProfile ? inheritedProfile->name.c_str() : GetProfileName(target->defaultProfile));
		ImGui::BeginDisabled(!a_allowEdits);
		const auto createLabel = std::format("Create {} Profile", GetContextScopeName(a_scope));
		if (ImGui::Button(createLabel.c_str()))
			SaveCurrentLocationOverride(*target);
		ImGui::EndDisabled();
		Util::AddTooltip("Add a profile for this scope to adjust Lighting, Color, Bloom and Water on top of the inherited values.", ImGuiHoveredFlags_AllowWhenDisabled);
		DrawPresetShortcut();
		return;
	}

	ImGui::TextWrapped("%s profile for %s.", GetContextScopeName(a_scope), contextProfile->name.c_str());
	DrawLocationOverrideProfileEditor(
		*contextProfile,
		"Profile Values",
		a_showAdvancedControls,
		a_allowEdits,
		"Save Profile",
		false);
	DrawPresetShortcut();
}

void AdaptiveBrightness::DrawPresetShortcut()
{
	if (ImGui::Button("Share Visuals")) {
		MenuUI::SettingsPage::Select("AdaptiveBrightness", "presets");
	}
	Util::AddTooltip("Open complete Visuals profiles. Exports include all saved places; older partial files can still be imported.");
}

void AdaptiveBrightness::DrawProfileSettings(ProfileSettings& a_profile, const char* a_sectionTitle, bool a_showAdvancedControls, bool a_allowEdits, bool a_locationLayer)
{
	ClampProfileSettings(a_profile);

	MenuUI::SectionHeading(a_sectionTitle);
	DrawProfileControls(a_profile, "##ProfileControlSections", a_showAdvancedControls, false, a_allowEdits, a_locationLayer);
	ClampProfileSettings(a_profile);
}

void AdaptiveBrightness::DrawColorSettings(ProfileSettings& a_profile)
{
	Util::Widgets::SliderFloat("Contrast", &a_profile.contrast, kContrastMin, kContrastMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("Whole-scene contrast, including sky and bloom. Below 1 softens contrast; above 1 deepens shadows and brightens highlights. Active layers multiply.");
	Util::Widgets::SliderFloat("Saturation", &a_profile.saturation, 0.0f, kSaturationMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("Whole-scene colour strength. 0 is monochrome; 1 is unchanged; higher strengthens colour. Active layers multiply.");
	const auto disabled = Util::DisableGuard(!a_profile.advanced);
	Util::Widgets::SliderFloat("Scene Gamma Offset", &a_profile.appearance.sceneGammaOffset, kGammaOffsetMin, kGammaOffsetMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::AddTooltip("Adjusts whole-scene midtones: negative brightens; positive darkens; 0 is unchanged. Requires this layer's Apply Detailed Lighting Adjustments under Lighting.");
}

namespace
{
	using ProfileSettings = AdaptiveBrightness::ProfileSettings;
	using Appearance = AdaptiveBalanceAppearanceSettings;

	constexpr const AdaptiveBalanceAppearance::ScalarField* FindAppearanceScalar(float Appearance::* member)
	{
		for (const auto& field : AdaptiveBalanceAppearance::kScalars)
			if (field.member == member)
				return &field;
		return nullptr;
	}

	struct LightingControl
	{
		const char* name;
		const char* label;
		const char* group;
		const char* target;
		const char* tooltip;
		float ProfileSettings::* member;
		const AdaptiveBalanceAppearance::ScalarField* appearance;
		float minimum;
		float maximum;
	};
	constexpr const char* kSaturationHelp = "Colour strength. 0 removes original colour; 1 preserves it; higher strengthens it.";
	constexpr const char* kGammaHelp = "Adjusts midtones: negative brightens; positive darkens. 0 leaves them unchanged.";
	constexpr const char* kColourCurveHelp = "Reshapes colour and brightness. 1 is unchanged; lower lifts dark colours; higher deepens them and boosts very bright colours.";
	constexpr const char* kLocalBrightnessHelp = "Scales brightness. 1 is unchanged; 0 removes this light. Spotlight and omnidirectional adjustments also apply.";
	constexpr const char* kSubtypeBrightnessHelp = "Scales brightness together with the parent light group. 1 is unchanged; 0 removes this light.";
	constexpr std::array kLightingControls{
		LightingControl{ "directionalLightMult", "Directional Light Brightness", "Sun, Moon & Ambient", "Sun & Moonlight", "Brightness of sunlight and moonlight on surfaces. 1 is unchanged; 0 removes this light.", &ProfileSettings::directionalLightMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "directionalGammaOffset", "Directional Gamma Offset", "Sun, Moon & Ambient", "Sun & Moonlight", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::directionalGammaOffset), 0.0f, 0.0f },
		LightingControl{ "directionalSaturation", "Directional Saturation", "Sun, Moon & Ambient", "Sun & Moonlight", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::directionalSaturation), 0.0f, 0.0f },
		LightingControl{ "directionalCurve", "Directional Colour Curve", "Sun, Moon & Ambient", "Sun & Moonlight", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::directionalCurve), 0.0f, 0.0f },
		LightingControl{ "ambientMult", "Ambient Brightness", "Sun, Moon & Ambient", "Ambient Light", "Brightness of ambient fill light. 1 is unchanged; 0 removes it.", &ProfileSettings::ambientMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "ambientGammaOffset", "Ambient Gamma Offset", "Sun, Moon & Ambient", "Ambient Light", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::ambientGammaOffset), 0.0f, 0.0f },
		LightingControl{ "ambientSaturation", "Ambient Saturation", "Sun, Moon & Ambient", "Ambient Light", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::ambientSaturation), 0.0f, 0.0f },
		LightingControl{ "pointLightSaturation", "All Local Lights Saturation", "Local Lights", "All Local Lights", "Colour strength for all local lights after their group adjustments. 0 removes colour; 1 leaves it unchanged.", &ProfileSettings::pointLightSaturation, nullptr, 0.0f, kSaturationMax },
		LightingControl{ "pointLightCurve", "Local Light Authored Colour Curve", "Local Lights", "All Local Lights", "Reshapes the original local-light colours. 1 is unchanged; lower lifts dark colours; higher deepens them and boosts very bright colours.", &ProfileSettings::pointLightCurve, nullptr, kPointLightCurveMin, kPointLightCurveMax },
		LightingControl{ "pointLightMult", "Standard Lights Brightness", "Local Lights", "Standard Lights", kLocalBrightnessHelp, &ProfileSettings::pointLightMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "pointLightGammaOffset", "Standard Lights Gamma Offset", "Local Lights", "Standard Lights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::pointLightGammaOffset), 0.0f, 0.0f },
		LightingControl{ "nonlinearPointLightSaturation", "Standard Lights Saturation", "Local Lights", "Standard Lights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::nonlinearPointLightSaturation), 0.0f, 0.0f },
		LightingControl{ "spotlightMult", "Standard Spotlights Brightness", "Local Lights", "Standard Spotlights", kSubtypeBrightnessHelp, &ProfileSettings::spotlightMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "spotlightSaturation", "Standard Spotlights Saturation", "Local Lights", "Standard Spotlights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::spotlightSaturation), 0.0f, 0.0f },
		LightingControl{ "spotlightGammaOffset", "Standard Spotlights Gamma Offset", "Local Lights", "Standard Spotlights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::spotlightGammaOffset), 0.0f, 0.0f },
		LightingControl{ "omnidirectionalBulbMult", "Standard Omnidirectional Brightness", "Local Lights", "Standard Omnidirectional Lights", kSubtypeBrightnessHelp, &ProfileSettings::omnidirectionalBulbMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "omnidirectionalBulbSaturation", "Standard Omnidirectional Saturation", "Local Lights", "Standard Omnidirectional Lights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::omnidirectionalBulbSaturation), 0.0f, 0.0f },
		LightingControl{ "omnidirectionalBulbGammaOffset", "Standard Omnidirectional Gamma Offset", "Local Lights", "Standard Omnidirectional Lights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::omnidirectionalBulbGammaOffset), 0.0f, 0.0f },
		LightingControl{ "linearPointLightMult", "Linear-authored Lights Brightness", "Local Lights", "Linear-authored Lights", kLocalBrightnessHelp, &ProfileSettings::linearPointLightMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "linearPointLightSaturation", "Linear-authored Lights Saturation", "Local Lights", "Linear-authored Lights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::linearPointLightSaturation), 0.0f, 0.0f },
		LightingControl{ "linearPointLightGammaOffset", "Linear-authored Lights Gamma Offset", "Local Lights", "Linear-authored Lights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::linearPointLightGammaOffset), 0.0f, 0.0f },
		LightingControl{ "linearSpotlightMult", "Linear-authored Spotlights Brightness", "Local Lights", "Linear-authored Spotlights", kSubtypeBrightnessHelp, &ProfileSettings::linearSpotlightMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "linearSpotlightSaturation", "Linear-authored Spotlights Saturation", "Local Lights", "Linear-authored Spotlights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::linearSpotlightSaturation), 0.0f, 0.0f },
		LightingControl{ "linearSpotlightGammaOffset", "Linear-authored Spotlights Gamma Offset", "Local Lights", "Linear-authored Spotlights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::linearSpotlightGammaOffset), 0.0f, 0.0f },
		LightingControl{ "linearOmnidirectionalBulbMult", "Linear-authored Omnidirectional Brightness", "Local Lights", "Linear-authored Omnidirectional Lights", kSubtypeBrightnessHelp, &ProfileSettings::linearOmnidirectionalBulbMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "linearOmnidirectionalBulbSaturation", "Linear-authored Omnidirectional Saturation", "Local Lights", "Linear-authored Omnidirectional Lights", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::linearOmnidirectionalBulbSaturation), 0.0f, 0.0f },
		LightingControl{ "linearOmnidirectionalBulbGammaOffset", "Linear-authored Omnidirectional Gamma Offset", "Local Lights", "Linear-authored Omnidirectional Lights", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::linearOmnidirectionalBulbGammaOffset), 0.0f, 0.0f },
		LightingControl{ "emitColorMult", "Emissive Brightness", "Emissive Materials & Eyes", "Emissive Materials", "Brightness of self-lit materials. 1 is unchanged; 0 removes their self-lighting.", &ProfileSettings::emitColorMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "emissiveSaturation", "Emissive Saturation", "Emissive Materials & Eyes", "Emissive Materials", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::emissiveSaturation), 0.0f, 0.0f },
		LightingControl{ "emissiveGammaOffset", "Emissive Gamma Offset", "Emissive Materials & Eyes", "Emissive Materials", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::emissiveGammaOffset), 0.0f, 0.0f },
		LightingControl{ "glowmapMult", "Glowmap Brightness", "Emissive Materials & Eyes", "Glowmaps", "Brightness of glow textures. 1 is unchanged; 0 removes their glow.", &ProfileSettings::glowmapMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "glowmapSaturation", "Glowmaps Saturation", "Emissive Materials & Eyes", "Glowmaps", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::glowmapSaturation), 0.0f, 0.0f },
		LightingControl{ "glowmapGammaOffset", "Glowmaps Gamma Offset", "Emissive Materials & Eyes", "Glowmaps", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::glowmapGammaOffset), 0.0f, 0.0f },
		LightingControl{ "eyeSpecularBrightness", "Eye Specular Brightness", "Emissive Materials & Eyes", "Eyes", "Brightness of eye highlights and reflections. 1 is unchanged; 0 removes them. Eye Brightness also applies.", nullptr, FindAppearanceScalar(&Appearance::eyeSpecularBrightness), 0.0f, 0.0f },
		LightingControl{ "eyeBrightness", "Eye Brightness", "Emissive Materials & Eyes", "Eyes", "Brightness of the whole eye, including highlights and reflections. 1 is unchanged; 0 makes it black.", nullptr, FindAppearanceScalar(&Appearance::eyeBrightness), 0.0f, 0.0f },
		LightingControl{ "fireIntensity", "Flame Intensity", "Fire & Effects", "Visible Flames", "Brightness of visible flames. 1 is unchanged. Light cast onto nearby surfaces is controlled under Local lights.", &ProfileSettings::fireIntensity, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "fireSaturation", "Flame Saturation", "Fire & Effects", "Visible Flames", kSaturationHelp, &ProfileSettings::fireSaturation, nullptr, 0.0f, kSaturationMax },
		LightingControl{ "fireCurve", "Flame Brightness Curve", "Fire & Effects", "Visible Flames", "Reshapes flame brightness while preserving its colour. 1 is unchanged; lower lifts dim flames; higher deepens them and boosts bright cores.", &ProfileSettings::fireCurve, nullptr, kFireCurveMin, kFireCurveMax },
		LightingControl{ "effectBrightness", "Weather-lit Effect Brightness", "Fire & Effects", "Weather-lit Effects", "Brightness of weather or ambient lighting received by effects. 1 is unchanged; 0 removes this lighting.", &ProfileSettings::effectBrightness, nullptr, 0.0f, kGlobalSkyBrightnessMax },
		LightingControl{ "effectSaturation", "Weather-lit Effect Saturation", "Fire & Effects", "Weather-lit Effects", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::effectSaturation), 0.0f, 0.0f },
		LightingControl{ "effectGammaOffset", "Weather-lit Effect Gamma Offset", "Fire & Effects", "Weather-lit Effects", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::effectGammaOffset), 0.0f, 0.0f },
		LightingControl{ "effectLightingMult", "Lit Effect Brightness", "Fire & Effects", "Lit Effect Materials", "Scales lighting received by lit effects, including local lights. 1 is unchanged; 0 removes this lighting.", &ProfileSettings::effectLightingMult, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "effectLightingSaturation", "Lit Effect Saturation", "Fire & Effects", "Lit Effect Materials", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::effectLightingSaturation), 0.0f, 0.0f },
		LightingControl{ "effectLightingGammaOffset", "Lit Effect Gamma Offset", "Fire & Effects", "Lit Effect Materials", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::effectLightingGammaOffset), 0.0f, 0.0f },
		LightingControl{ "particleIntensity", "Particle Intensity", "Fire & Effects", "Particles", "Brightness of visible particles. 1 is unchanged; this does not change the light they cast.", nullptr, FindAppearanceScalar(&Appearance::particleIntensity), 0.0f, 0.0f },
		LightingControl{ "particleDirectionalInfluence", "Particle Received Sun / Moonlight", "Fire & Effects", "Particles", "Sunlight and moonlight received by particles. 1 is unchanged; 0 removes this lighting.", nullptr, FindAppearanceScalar(&Appearance::particleDirectionalInfluence), 0.0f, 0.0f },
		LightingControl{ "particleAmbientInfluence", "Particle Received Ambient Light", "Fire & Effects", "Particles", "Ambient light received by particles. 1 is unchanged; 0 removes this lighting.", nullptr, FindAppearanceScalar(&Appearance::particleAmbientInfluence), 0.0f, 0.0f },
		LightingControl{ "particlePointInfluence", "Particle Received Local Light", "Fire & Effects", "Particles", "Local light received by particles. 1 is unchanged; 0 removes this lighting. Does not change lights cast by particles.", nullptr, FindAppearanceScalar(&Appearance::particlePointInfluence), 0.0f, 0.0f },
		LightingControl{ "lightSpriteIntensity", "Glow Sprite Intensity", "Fire & Effects", "Glow Sprites", "Brightness of glow sprites, such as some magic effects. 1 is unchanged; their cast light is controlled separately.", nullptr, FindAppearanceScalar(&Appearance::lightSpriteIntensity), 0.0f, 0.0f },
		LightingControl{ "lightSpriteCurve", "Glow Sprite Curve", "Fire & Effects", "Glow Sprites", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::lightSpriteCurve), 0.0f, 0.0f },
		LightingControl{ "skyBrightnessMult", "Sky Brightness", "Sky", "Whole Sky", "Brightness of the sky and sky objects. 1 is unchanged. Clouds use Cloud Brightness.", &ProfileSettings::skyBrightnessMult, nullptr, 0.0f, kGlobalSkyBrightnessMax },
		LightingControl{ "skySaturation", "Sky Saturation", "Sky", "Whole Sky", kSaturationHelp, &ProfileSettings::skySaturation, nullptr, 0.0f, kSkySaturationMax },
		LightingControl{ "skyGammaOffset", "Sky Gamma Offset", "Sky", "Whole Sky", kGammaHelp, &ProfileSettings::skyGammaOffset, nullptr, kGammaOffsetMin, kGammaOffsetMax },
		LightingControl{ "skyTopIntensity", "Upper Sky Intensity", "Sky", "Upper Sky", "Brightness of the upper sky band. 1 is unchanged; Sky Brightness also applies.", nullptr, FindAppearanceScalar(&Appearance::skyTopIntensity), 0.0f, 0.0f },
		LightingControl{ "skyTopCurve", "Upper Sky Curve", "Sky", "Upper Sky", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::skyTopCurve), 0.0f, 0.0f },
		LightingControl{ "skyMiddleIntensity", "Middle Sky Intensity", "Sky", "Middle Sky", "Brightness of the middle sky band. 1 is unchanged; Sky Brightness also applies.", nullptr, FindAppearanceScalar(&Appearance::skyMiddleIntensity), 0.0f, 0.0f },
		LightingControl{ "skyMiddleCurve", "Middle Sky Curve", "Sky", "Middle Sky", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::skyMiddleCurve), 0.0f, 0.0f },
		LightingControl{ "skyHorizonIntensity", "Horizon Intensity", "Sky", "Horizon", "Brightness of the horizon band. 1 is unchanged; Sky Brightness also applies.", nullptr, FindAppearanceScalar(&Appearance::skyHorizonIntensity), 0.0f, 0.0f },
		LightingControl{ "skyHorizonCurve", "Horizon Curve", "Sky", "Horizon", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::skyHorizonCurve), 0.0f, 0.0f },
		LightingControl{ "sunGlareIntensity", "Sun Glare Intensity", "Sky", "Sun Glare", "Brightness of existing sun glare. 1 is unchanged; 0 removes it. Cannot add glare that the game is not drawing.", &ProfileSettings::sunGlareIntensity, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "sunGlareSaturation", "Sun Glare Saturation", "Sky", "Sun Glare", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::sunGlareSaturation), 0.0f, 0.0f },
		LightingControl{ "sunGlareGammaOffset", "Sun Glare Gamma Offset", "Sky", "Sun Glare", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::sunGlareGammaOffset), 0.0f, 0.0f },
		LightingControl{ "starsIntensity", "Stars Intensity", "Sky", "Stars", "Brightness of visible stars. 1 is unchanged; 0 makes them black.", nullptr, FindAppearanceScalar(&Appearance::starsIntensity), 0.0f, 0.0f },
		LightingControl{ "starsCurve", "Stars Colour Curve", "Sky", "Stars", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::starsCurve), 0.0f, 0.0f },
		LightingControl{ "moonCurve", "Moon Colour Curve", "Sky", "Moon Textures", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::moonCurve), 0.0f, 0.0f },
		LightingControl{ "moonEdgeTrim", "Moon Edge Trim (%)", "Sky", "Moon Textures", "Hides this percentage of each moon texture edge. 0 keeps the full texture. Large values can cut into the artwork; active layers add.", nullptr, FindAppearanceScalar(&Appearance::moonEdgeTrim), 0.0f, 0.0f },
		LightingControl{ "auroraIntensity", "Aurora Intensity", "Sky", "Auroras", "Brightness of auroras and replacement aurora models. 1 is unchanged; 0 makes them black without changing transparency.", nullptr, FindAppearanceScalar(&Appearance::auroraIntensity), 0.0f, 0.0f },
		LightingControl{ "auroraCurve", "Aurora Colour Curve", "Sky", "Auroras", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::auroraCurve), 0.0f, 0.0f },
		LightingControl{ "cloudBrightnessMult", "Cloud Brightness", "Clouds & Fog", "Clouds", "Brightness of cloud colour. 1 is unchanged; 0 makes clouds black. Use Cloud Opacity to hide them.", &ProfileSettings::cloudBrightnessMult, nullptr, 0.0f, kGlobalSkyBrightnessMax },
		LightingControl{ "cloudSaturation", "Cloud Saturation", "Clouds & Fog", "Clouds", kSaturationHelp, &ProfileSettings::cloudSaturation, nullptr, 0.0f, kSkySaturationMax },
		LightingControl{ "cloudGammaOffset", "Cloud Gamma Offset", "Clouds & Fog", "Clouds", kGammaHelp, &ProfileSettings::cloudGammaOffset, nullptr, kGammaOffsetMin, kGammaOffsetMax },
		LightingControl{ "cloudOpacity", "Cloud Opacity", "Clouds & Fog", "Clouds", "Cloud visibility. 1 is unchanged; 0 makes clouds transparent.", nullptr, FindAppearanceScalar(&Appearance::cloudOpacity), 0.0f, 0.0f },
		LightingControl{ "fogIntensity", "Distance Fog Opacity", "Clouds & Fog", "Distance Fog", "Amount of distance fog. 1 is unchanged; 0 removes it. Volumetric haze is controlled separately.", &ProfileSettings::fogIntensity, nullptr, 0.0f, kGlobalLightingMultiplierMax },
		LightingControl{ "fogGammaOffset", "Fog Colour Gamma Offset", "Clouds & Fog", "Distance Fog", kGammaHelp, &ProfileSettings::fogGammaOffset, nullptr, kGammaOffsetMin, kGammaOffsetMax },
		LightingControl{ "fogAlphaGammaOffset", "Fog Transparency Gamma Offset", "Clouds & Fog", "Distance Fog", "Reshapes distance-fog visibility: negative makes it more opaque; positive makes it clearer. 0 is unchanged.", &ProfileSettings::fogAlphaGammaOffset, nullptr, kGammaOffsetMin, kGammaOffsetMax },
		LightingControl{ "fogSaturation", "Vanilla Fog Saturation", "Clouds & Fog", "Distance Fog", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::fogSaturation), 0.0f, 0.0f },
		LightingControl{ "fogBrightness", "Fog Colour Brightness", "Clouds & Fog", "Distance Fog", "Brightness of the fog colour. 1 is unchanged; 0 makes the fog black without removing it.", nullptr, FindAppearanceScalar(&Appearance::fogBrightness), 0.0f, 0.0f },
		LightingControl{ "skyStaticBrightness", "Mist Lighting Brightness", "Clouds & Fog", "Sky Statics", "Brightness of lighting on sky objects and mist meshes. 1 is unchanged; use Mist Transparency to hide supported mist meshes.", &ProfileSettings::skyStaticBrightness, nullptr, 0.0f, kGlobalSkyBrightnessMax },
		LightingControl{ "skyStaticTransparency", "Mist Transparency", "Clouds & Fog", "Sky Statics", "Fades supported mist meshes. 0 leaves them visible; 1 hides them. Does not affect distance fog or volumetric haze.", &ProfileSettings::skyStaticTransparency, nullptr, 0.0f, 1.0f },
		LightingControl{ "skyStaticSaturation", "Sky Statics Saturation", "Clouds & Fog", "Sky Statics", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::skyStaticSaturation), 0.0f, 0.0f },
		LightingControl{ "skyStaticGammaOffset", "Sky Statics Gamma Offset", "Clouds & Fog", "Sky Statics", kGammaHelp, nullptr, FindAppearanceScalar(&Appearance::skyStaticGammaOffset), 0.0f, 0.0f },
		LightingControl{ "skyStaticCurve", "Mist Colour Curve", "Clouds & Fog", "Sky Statics", kColourCurveHelp, nullptr, FindAppearanceScalar(&Appearance::skyStaticCurve), 0.0f, 0.0f },
		LightingControl{ "vlGammaOffset", "Volumetric Lighting Gamma Offset", "Haze & Godrays", "Haze & Shafts", kGammaHelp, &ProfileSettings::vlGammaOffset, nullptr, kGammaOffsetMin, kGammaOffsetMax },
		LightingControl{ "volumetricIntensity", "Volumetric Lighting Intensity", "Haze & Godrays", "Haze & Shafts", "Brightness of both volumetric haze and light shafts. 1 is unchanged; 0 removes them. Lens flares are unaffected.", nullptr, FindAppearanceScalar(&Appearance::volumetricIntensity), 0.0f, 0.0f },
		LightingControl{ "volumetricSaturation", "Volumetric Lighting Saturation", "Haze & Godrays", "Haze & Shafts", kSaturationHelp, nullptr, FindAppearanceScalar(&Appearance::volumetricSaturation), 0.0f, 0.0f },
		LightingControl{ "godrayIntensity", "Godray Intensity Scale", "Haze & Godrays", "Godray Adjustments", "Brightness multiplier for light shafts. 1 preserves the Global > Godrays base; 0 removes shafts while retaining broad haze.", nullptr, FindAppearanceScalar(&Appearance::godrayIntensity), 0.0f, 0.0f },
		LightingControl{ "godrayOpacity", "Godray Opacity Scale", "Haze & Godrays", "Godray Adjustments", "Makes light shafts fainter or fuller. 1 preserves the Global > Godrays base; 0 removes shafts. Does not change broad haze.", nullptr, FindAppearanceScalar(&Appearance::godrayOpacity), 0.0f, 0.0f },
		LightingControl{ "godrayTintAmount", "Godray Custom Colour Contribution", "Haze & Godrays", "Godray Adjustments", "Blends light shafts toward Godray Custom Colour. 0 keeps the inherited colour; 1 replaces it.", nullptr, FindAppearanceScalar(&Appearance::godrayTintAmount), 0.0f, 0.0f },
		LightingControl{ "godraySaturation", "Godray Saturation Scale", "Haze & Godrays", "Godray Adjustments", "Colour strength of light shafts before custom colour is mixed in. 1 preserves the Global > Godrays base; 0 removes the original colour.", nullptr, FindAppearanceScalar(&Appearance::godraySaturation), 0.0f, 0.0f },
		LightingControl{ "cloudShadowStrength", "Cloud Shadow Strength", "Haze & Godrays", "Cloud Shadows", "Strength of cloud shadows when Cloud Shadows is active. 1 is unchanged; 0 removes their shading.", nullptr, FindAppearanceScalar(&Appearance::cloudShadowStrength), 0.0f, 0.0f },
	};

	struct LightingTarget
	{
		const char* group;
		const char* label;
		const char* tooltip;
	};
	constexpr std::array kLightingTargets{
		LightingTarget{ "Sun, Moon & Ambient", "Sun & Moonlight", "Sun and moonlight on surfaces. The visible sun, moon textures and ambient fill have separate controls." },
		LightingTarget{ "Sun, Moon & Ambient", "Ambient Light", "Vanilla or image-based ambient illumination. Direct sun, moonlight and local lights remain separate." },
		LightingTarget{ "Local Lights", "All Local Lights", "Shared colour adjustments for both colour-authoring groups, including spotlights and particle lights." },
		LightingTarget{ "Local Lights", "Standard Lights", "Lights without the Linear colour flag, including ordinary engine lights and generated particle lights." },
		LightingTarget{ "Local Lights", "Standard Spotlights", "Cone-shaped lights without the Linear colour flag. Also uses the Standard Lights adjustments." },
		LightingTarget{ "Local Lights", "Standard Omnidirectional Lights", "Lights radiating in all directions without the Linear colour flag. Also uses the Standard Lights adjustments. Generated particle lights do not receive this subtype." },
		LightingTarget{ "Local Lights", "Linear-authored Lights", "Lights carrying the Linear colour flag. This describes authored colour, not distance falloff, and does not require the global Linear Lighting feature." },
		LightingTarget{ "Local Lights", "Linear-authored Spotlights", "Cone-shaped lights carrying the Linear colour flag. Also uses the Linear-authored Lights adjustments." },
		LightingTarget{ "Local Lights", "Linear-authored Omnidirectional Lights", "Lights radiating in all directions with the Linear colour flag. Also uses the Linear-authored Lights adjustments." },
		LightingTarget{ "Emissive Materials & Eyes", "Emissive Materials", "Self-lit material colour. Lights cast onto nearby surfaces are controlled under Local lights." },
		LightingTarget{ "Emissive Materials & Eyes", "Glowmaps", "Glow supplied by material textures. Visible glow and cast light are independent contributions." },
		LightingTarget{ "Emissive Materials & Eyes", "Eyes", "Brightness of the whole eye and of its shiny highlights can be adjusted separately." },
		LightingTarget{ "Fire & Effects", "Visible Flames", "Visible flame colour, including similarly authored effects. Cast light is controlled under Local lights." },
		LightingTarget{ "Fire & Effects", "Weather-lit Effects", "Weather or ambient/directional lighting applied to effect meshes. The effect material lighting controls remain a separate stage." },
		LightingTarget{ "Fire & Effects", "Lit Effect Materials", "Lighting received by effects such as magic and smoke, including local lights. Can combine with Effect illumination." },
		LightingTarget{ "Fire & Effects", "Particles", "Particle appearance and light received by particles. Received-light controls do not adjust lights emitted by the particles." },
		LightingTarget{ "Fire & Effects", "Glow Sprites", "Additive non-fire sprites, including some magic effects. Their emitted local lights remain separate." },
		LightingTarget{ "Sky", "Whole Sky", "Overall sky colour; clouds retain their own controls." },
		LightingTarget{ "Sky", "Upper Sky", "Upper sky-gradient band. Composes with the whole-sky adjustments." },
		LightingTarget{ "Sky", "Middle Sky", "Middle sky-gradient band. Composes with the whole-sky adjustments." },
		LightingTarget{ "Sky", "Horizon", "Horizon sky-gradient band. Composes with the whole-sky adjustments." },
		LightingTarget{ "Sky", "Sun Glare", "Glare already rendered by the engine. These controls do not restore absent glare or weather lens flares." },
		LightingTarget{ "Sky", "Stars", "Visible star appearance. Surface lighting remains independent." },
		LightingTarget{ "Sky", "Moon Textures", "Visible moon textures without changing phases or moonlight on surfaces." },
		LightingTarget{ "Sky", "Auroras", "Auroras and models installed in their place. Brightness and colour changes preserve their transparency." },
		LightingTarget{ "Clouds & Fog", "Clouds", "Cloud colour and opacity. Cloud shadows have their own strength control." },
		LightingTarget{ "Clouds & Fog", "Distance Fog", "Distance-fog opacity and colour. Volumetric haze remains separate." },
		LightingTarget{ "Clouds & Fog", "Sky Statics", "Mist meshes and their lighting. Colour curve, gamma and transparency remain independent." },
		LightingTarget{ "Haze & Godrays", "Haze & Shafts", "Overall volumetric haze and shafts before lens flares. Atmospheric Clarity remains in Global > Godrays." },
		LightingTarget{ "Haze & Godrays", "Godray Adjustments", "Adjustments to the exterior/interior bases in Global > Godrays. Apply to light shafts, independently of broad haze." },
		LightingTarget{ "Haze & Godrays", "Cloud Shadows", "Strength of the active Cloud Shadows feature." },
	};

	struct LightingTint
	{
		const char* name;
		const char* label;
		const char* group;
		const char* target;
		float3 Appearance::* member;
	};
	constexpr std::array kLightingTints{
		LightingTint{ "directionalTint", "Directional Tint", "Sun, Moon & Ambient", "Sun & Moonlight", &Appearance::directionalTint },
		LightingTint{ "fogTint", "Fog Tint", "Clouds & Fog", "Distance Fog", &Appearance::fogTint },
		LightingTint{ "cloudTint", "Cloud Tint", "Clouds & Fog", "Clouds", &Appearance::cloudTint },
		LightingTint{ "skyTopTint", "Upper Sky Tint", "Sky", "Upper Sky", &Appearance::skyTopTint },
		LightingTint{ "skyMiddleTint", "Middle Sky Tint", "Sky", "Middle Sky", &Appearance::skyMiddleTint },
		LightingTint{ "skyHorizonTint", "Horizon Tint", "Sky", "Horizon", &Appearance::skyHorizonTint },
		LightingTint{ "skyStaticTint", "Mist Tint", "Clouds & Fog", "Sky Statics", &Appearance::skyStaticTint },
		LightingTint{ "godrayTint", "Godray Custom Colour", "Haze & Godrays", "Godray Adjustments", &Appearance::godrayTint },
	};

	consteval bool HasCompleteLightingLayout()
	{
		const auto hasTarget = [](const auto& field) {
			return std::ranges::count_if(kLightingTargets, [&](const auto& target) {
				return std::string_view(field.target) == target.label && std::string_view(field.group) == target.group;
			}) == 1;
		};
		for (const auto& scalar : AdaptiveBalanceAppearance::kScalars) {
			if (scalar.member == &Appearance::sceneGammaOffset)
				continue;
			if (std::ranges::count(kLightingControls, &scalar, &LightingControl::appearance) != 1)
				return false;
		}
		for (const auto& tint : AdaptiveBalanceAppearance::kTints)
			if (std::ranges::count(kLightingTints, tint.member, &LightingTint::member) != 1)
				return false;
		for (const auto& field : kLightingControls) {
			if ((field.member == nullptr) == (field.appearance == nullptr))
				return false;
			if (!hasTarget(field))
				return false;
			if (field.member && std::ranges::count(kLightingControls, field.member, &LightingControl::member) != 1)
				return false;
		}
		for (const auto& field : kLightingTints)
			if (!hasTarget(field))
				return false;
		return true;
	}
	static_assert(HasCompleteLightingLayout());

	void DrawLightingTarget(ProfileSettings& profile, const LightingTarget& target)
	{
		MenuUI::SectionHeading(target.label, target.tooltip);
		MenuUI::DetailGrid grid(target.label, 3, ImGui::GetFontSize() * 24);
		const Util::Widgets::ControlLayout controls(true);
		for (const auto& field : kLightingControls) {
			if (std::string_view(field.target) != target.label)
				continue;
			grid.Next();
			float& value = field.appearance ? profile.appearance.*(field.appearance->member) : profile.*(field.member);
			const float minimum = field.appearance ? field.appearance->minimum : field.minimum;
			const float maximum = field.appearance ? field.appearance->maximum : field.maximum;
			Util::Widgets::SliderFloat(field.label, &value, minimum, maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextWrapped("%s: %s", target.label, field.tooltip);
		}
		for (const auto& field : kLightingTints) {
			if (std::string_view(field.target) != target.label)
				continue;
			grid.Next();
			auto& tint = profile.appearance.*(field.member);
			Util::Widgets::ColorEdit3(field.label, &tint.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextWrapped("%s: %s", target.label, field.member == &Appearance::godrayTint ? "Colour mixed into light shafts by Godray Custom Colour Contribution. Has no effect when that contribution is 0." : "White preserves colour. Other colours tint it; active layers multiply their tints.");
		}
	}
}

void AdaptiveBrightness::DrawLightingSettings(ProfileSettings& a_profile, bool a_showAdvancedControls, bool a_globalLayer)
{
	Util::Widgets::SliderFloat("Scene Brightness", &a_profile.brightness, kBrightnessMin, kBrightnessMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::AddTooltip("Balances scene brightness across lighting, glowing materials, sky, fog and water. 1 is unchanged. Works even when detailed lighting adjustments are off.");
	if (a_globalLayer) {
		Util::Widgets::SliderFloat("Moon Reflection Strength", &settings.moonReflectionStrength,
			kMoonReflectionStrengthMin, kMoonReflectionStrengthMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::AddTooltip("Brightness of direct moonlit highlights on materials and water. 1 is unchanged; 0 removes them. Does not change moon textures or diffuse moonlight.");
		Util::Widgets::Checkbox("Ambient Lighting for Effects and Sky Statics", &settings.useAmbientEffectLighting);
		Util::AddTooltip("Lights effects and sky objects using ambient light and shadowed sunlight or moonlight. Off uses their weather lighting. Works without detailed lighting adjustments.");
	}
	if (!a_showAdvancedControls)
		return;

	Util::Widgets::Checkbox("Apply Detailed Lighting Adjustments", &a_profile.advanced);
	Util::AddTooltip("Applies this layer's detailed lighting, atmosphere and scene gamma. Off keeps your values. Active layers multiply brightness, saturation and curves, and add gamma offsets.");
	const char* groups[] = { "Sun, Moon & Ambient", "Local Lights", "Emissive Materials & Eyes", "Fire & Effects", "Sky", "Clouds & Fog", "Haze & Godrays" };
	for (const auto* group : groups) {
		MenuUI::SettingsSearch::PrepareGroup(group);
		if (!ImGui::CollapsingHeader(group))
			continue;
		const auto disabled = Util::DisableGuard(!a_profile.advanced);
		for (const auto& target : kLightingTargets)
			if (std::string_view(target.group) == group)
				DrawLightingTarget(a_profile, target);
	}
	AdaptiveBalanceAppearance::Sanitize(a_profile.appearance);
}

void AdaptiveBrightness::DrawBloomSettings(
	ProfileSettings& a_profile,
	bool a_showAdvancedControls,
	bool a_globalLayer)
{
	if (a_globalLayer) {
		Util::Widgets::Checkbox("Enable Bloom Enhancement", &settings.bloomEnabled);
		Util::AddTooltip("Enables bloom enhancement for all layers. Off keeps game bloom and your settings. Requires game bloom.");
	} else
		ImGui::TextWrapped("Global enhancement: %s", settings.bloomEnabled ? "on" : "off");
	Bloom::DrawProfileControls(a_profile.bloom, a_profile.bloomPresets);
	if (IsRuntimeEnabled() && settings.bloomEnabled) {
		const auto effective = GetEffectiveBloomSettings();
		const float strength = effective.EnhancementIntensity * effective.BlendWeight;
		ImGui::TextWrapped("Applied bloom strength: %.2f / %.2f", strength, Bloom::kEnhancementIntensityMax);
		Util::AddTooltip("Game bloom is required. Black Bloom Tint or low Compression Ceiling can hide strength changes.");
	} else {
		ImGui::TextWrapped("Bloom enhancement: off (%s).", settings.bloomEnabled ? "Visuals inactive" : "global setting disabled");
	}
	if (!a_globalLayer) {
		ImGui::TextWrapped("Global strength: %.2f", settings.globalProfile.bloom.EnhancementIntensity);
		Util::AddTooltip("Global Bloom Strength; active layers can add to it, up to 6 combined.");
	}
	if (!a_showAdvancedControls)
		return;

	Util::Widgets::Checkbox("Show Bloom Shaping Controls", &a_profile.bloomAdvanced);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("Shows shaping controls; hiding them keeps their effects.");
	if (!a_profile.bloomAdvanced)
		return;

	ImGui::Indent();
	Bloom::DrawAdvancedProfileSettings(a_profile.bloom);
	ImGui::Unindent();
}

void AdaptiveBrightness::DrawWaterSettings(
	ProfileSettings& a_profile,
	bool a_showAdvancedControls,
	bool a_globalLayer)
{
	WaterAppearance::DrawProfileControls(a_profile.water);
	if (!a_showAdvancedControls)
		return;

	MenuUI::SectionHeading("Waves and Wind", "Wind-driven waves vary Base Wave Amplitude between the calm and strong-wind scales. Wind off uses the base alone.");
	WaterAppearance::DrawWaveAmplitudeControl(a_profile.water);
	DrawWaterWindSettings(a_profile, a_globalLayer);

	ImGui::Separator();
	Util::Widgets::Checkbox("Show Detailed Water Controls", &a_profile.waterAdvanced);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Shows this layer's water appearance controls. Hiding them keeps their effect.");
	if (a_profile.waterAdvanced) {
		ImGui::Indent();
		Util::Widgets::SliderFloat("Water Color Gamma", &a_profile.waterGammaOffset, kGammaOffsetMin, kGammaOffsetMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Adjusts water-colour midtones: negative brightens; positive darkens; 0 is unchanged. Active layers add. Separate from Water Brightness.");
		WaterAppearance::DrawAdvancedProfileSettings(a_profile.water);
		ImGui::Unindent();
	}
}

void AdaptiveBrightness::DrawWaterWindSettings(ProfileSettings& a_profile, bool a_globalLayer)
{
	auto& waterWind = a_profile.waterWind;
	if (a_globalLayer) {
		waterWind.overrideEnabled = true;
		if (Util::Widgets::Checkbox("Enable Wind-Driven Waves", &waterWind.enabled))
			ResetWaterWindSmoothing();
	} else {
		if (Util::Widgets::Checkbox("Override Wind Enable", &waterWind.overrideEnabled))
			ResetWaterWindSmoothing();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("Leave off to inherit whether wind-driven waves are enabled by earlier global, base, or location layers.");
		ImGui::BeginDisabled(!waterWind.overrideEnabled);
		if (Util::Widgets::Checkbox("Enable Wind-Driven Waves", &waterWind.enabled))
			ResetWaterWindSmoothing();
		ImGui::EndDisabled();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("On: wave size follows the weather wind; indoors uses the calm-wave setting. Off: keeps your base wave size. Changes blend smoothly.");
	}

	SanitizeWaterWindSettings(waterWind);
	const bool layerDisabled = a_globalLayer ? !waterWind.enabled : waterWind.overrideEnabled && !waterWind.enabled;
	ImGui::BeginDisabled(layerDisabled);
	Util::Widgets::SliderFloat("Calm Wave Scale", &waterWind.calmWaveMultiplier, kWaterWindMultiplierMin, kWaterWindMultiplierMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Multiply Base Wave Amplitude in calm weather after composing profiles. Final amplitude is capped at 2.");
	Util::Widgets::SliderFloat("Strong Wind Wave Scale", &waterWind.strongWindWaveMultiplier, kWaterWindMultiplierMin, kWaterWindMultiplierMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("Multiply Base Wave Amplitude at maximum wind after composing profiles. Final amplitude is capped at 2.");

	const float windSpeed = GetSmoothedWaterWindSpeed();
	const float waveMultiplier = GetWaterWindWaveMultiplier(waterWind, windSpeed);
	ImGui::TextDisabled("Layer wind: %.0f%%  Wave adjustment: %.2fx", windSpeed * 100.0f, waveMultiplier);
	ImGui::EndDisabled();
}

void AdaptiveBrightness::DrawLocationOverrides(bool a_includePresetControls, bool a_showAdvancedControls, bool a_allowEdits)
{
	MenuUI::SectionHeading("Location Override Profiles", "Layers apply after the base profile, from broad to specific: parent/current worldspaces > location hierarchy > exact cell. Legacy profiles replace broader context layers at their position to preserve their saved look.");

	{
		const auto disabled = Util::DisableGuard(!a_allowEdits);
		Util::Widgets::Checkbox("Smooth same-cell scene changes", &settings.smoothSameCellSceneChanges);
		Util::AddTooltip("Off by default. Smooths scene-preset and sky-lighting override changes when you move between locations inside the same exterior cell. Uses the preset's location transition duration (5 seconds by default). Existing cell-crossing fades are unchanged; loading screens, interiors and worldspace changes remain immediate. Active fades add CPU work to blend and apply settings, at most about 30 times per second; cost grows with the number of affected settings. No extra rendering pass is added, but blended settings can change rendering cost. Does not smooth legacy Visuals location profiles.");
	}

	const auto targets = GetCurrentLocationOverrideTargets();
	const auto* activeOverride = GetActiveLocationOverride();
	const auto& activeLayers = GetActiveLocationLayers();
	std::optional<Profile> currentProfile;
	if (GetCurrentPlayerCell(RE::PlayerCharacter::GetSingleton()))
		currentProfile = GetCurrentProfileForUI();

	if (activeOverride && currentProfile) {
		ImGui::TextWrapped("Using %zu saved location layer%s here; most specific is \"%s\". Base profile: %s.", activeLayers.size(), activeLayers.size() == 1 ? "" : "s", activeOverride->name.c_str(), GetProfileName(*currentProfile));
	} else if (currentProfile) {
		ImGui::TextWrapped("Using base profile %s here. No saved override matches this place.", GetProfileName(*currentProfile));
	} else {
		MenuUI::AvailabilityNotice("Current location context is unavailable while no cell is loaded.");
	}

	const auto drawTargetAction = [&](const std::optional<LocationOverrideTarget>& a_target, const char* a_scope, const char* a_description) {
		if (!a_target)
			return;

		const bool hasSavedTarget = FindLocationOverride(a_target->key) != nullptr;
		const auto buttonLabel = std::format("{} {} Override", hasSavedTarget ? "Open" : "Create", a_scope);
		ImGui::PushID(a_target->key.c_str());
		ImGui::BeginDisabled(!a_allowEdits && !hasSavedTarget);
		if (ImGui::Button(buttonLabel.c_str())) {
			if (a_allowEdits) {
				SaveCurrentLocationOverride(*a_target);
			} else {
				ClearLocationOverrideSelection();
				selectedLocationOverrideKey = a_target->key;
			}
		}
		ImGui::EndDisabled();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", a_description);
		ImGui::SameLine();
		ImGui::TextDisabled("%s", a_target->name.c_str());
		ImGui::TextDisabled("Form %s, %s, COC %s", a_target->type.c_str(), a_target->key.c_str(), GetCocLabel(a_target->cocCode));
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("The COC code is captured from the current cell as a navigation shortcut.");
		ImGui::PopID();
	};

	drawTargetAction(
		targets.worldspace,
		"Worldspace",
		"Applies throughout this game worldspace and its child worldspaces, before more specific location layers.");
	drawTargetAction(
		targets.region,
		"Location",
		"Applies throughout this hold or regional location and its descendants, before more specific layers.");
	drawTargetAction(
		targets.city,
		"City",
		"Applies throughout this city, town, or settlement and its descendants, before specific-location and exact-cell layers.");
	drawTargetAction(
		targets.location,
		"Specific Location",
		"Applies to this specific location and its descendants, before an exact-cell layer.");
	drawTargetAction(
		targets.cell,
		"Exact Cell",
		"Applies only to this exact cell and is composed last.");

	if (!targets.worldspace && !targets.region && !targets.city && !targets.cell && !targets.location) {
		ImGui::TextDisabled("No current worldspace, location, or cell form is available.");
	}
	ImGui::TextDisabled("%zu saved override%s.", settings.locationOverrides.size(), settings.locationOverrides.size() == 1 ? "" : "s");

	if (a_includePresetControls) {
		if (ImGui::Button("Share Visuals")) {
			MenuUI::SettingsPage::Select("AdaptiveBrightness", "presets");
		}
		Util::AddTooltip("Open complete Visuals profiles. Exports include this saved-place list.");
	}
	MenuUI::SectionHeading("Saved Overrides", a_allowEdits ?
												  "Overrides match worldspace, region, city, specific location or cell. Select a row to edit it." :
												  "Overrides match worldspace, region, city, specific location or cell. Select a row to review it.");
	if (const auto* status = locationTeleportStatus.load(std::memory_order_acquire))
		ImGui::TextWrapped("%s", status);

	if (settings.locationOverrides.empty()) {
		ClearLocationOverrideSelection();
		ImGui::TextDisabled("No location overrides saved.");
		return;
	}

	enum LocationOverrideColumn : ImGuiID
	{
		ColLocation,
		ColForm,
		ColKey,
		ColCoc,
		ColActions
	};

	std::vector<std::size_t> sortedIndices(settings.locationOverrides.size());
	std::iota(sortedIndices.begin(), sortedIndices.end(), 0);

	const auto compareOverrides = [&](std::size_t a_lhsIndex, std::size_t a_rhsIndex, const ImGuiTableColumnSortSpecs& a_spec) {
		const auto& lhs = settings.locationOverrides[a_lhsIndex];
		const auto& rhs = settings.locationOverrides[a_rhsIndex];

		int cmp = 0;
		switch (a_spec.ColumnUserID) {
		case ColLocation:
			cmp = CompareString(lhs.name, rhs.name);
			break;
		case ColForm:
			cmp = CompareString(lhs.type, rhs.type);
			break;
		case ColKey:
			cmp = CompareString(lhs.key, rhs.key);
			break;
		case ColCoc:
			cmp = CompareString(lhs.cocCode, rhs.cocCode);
			break;
		default:
			cmp = CompareString(lhs.key, rhs.key);
			break;
		}

		if (cmp == 0)
			cmp = CompareString(lhs.key, rhs.key);

		const bool ascending = a_spec.SortDirection != ImGuiSortDirection_Descending;
		return ascending ? cmp < 0 : cmp > 0;
	};

	if (ImGui::BeginTable("##AdaptiveBrightnessLocationOverrides", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable | ImGuiTableFlags_SizingStretchProp)) {
		const float actionColumnWidth = std::max(
			96.0f * Util::GetUIScale(),
			ImGui::CalcTextSize("Edit").x + ImGui::CalcTextSize("Copy").x + ImGui::GetStyle().FramePadding.x * 4.0f + ImGui::GetStyle().ItemSpacing.x + 8.0f);

		ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_WidthStretch, 2.0f, ColLocation);
		ImGui::TableSetupColumn("Form", ImGuiTableColumnFlags_WidthFixed, 64.0f * Util::GetUIScale(), ColForm);
		ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 1.6f, ColKey);
		ImGui::TableSetupColumn("coc", ImGuiTableColumnFlags_WidthStretch, 2.0f, ColCoc);
		ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, actionColumnWidth, ColActions);
		ImGui::TableHeadersRow();

		if (auto* sortSpecs = ImGui::TableGetSortSpecs(); sortSpecs && sortSpecs->SpecsCount > 0) {
			std::sort(sortedIndices.begin(), sortedIndices.end(), [&](std::size_t a_lhsIndex, std::size_t a_rhsIndex) {
				for (int i = 0; i < sortSpecs->SpecsCount; ++i) {
					const auto& spec = sortSpecs->Specs[i];
					if (compareOverrides(a_lhsIndex, a_rhsIndex, spec))
						return true;
					if (compareOverrides(a_rhsIndex, a_lhsIndex, spec))
						return false;
				}

				return a_lhsIndex < a_rhsIndex;
			});
			sortSpecs->SpecsDirty = false;
		}

		std::size_t deleteIndex = kInvalidLocationOverrideIndex;
		const auto* teleportBlockReason = GetLocationTeleportBlockReason();

		for (const auto overrideIndex : sortedIndices) {
			auto& locationOverride = settings.locationOverrides[overrideIndex];
			const bool selected = selectedLocationOverrideKey == locationOverride.key;
			const auto selectOverride = [&]() {
				if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
					selectedLocationOverrideKey = locationOverride.key;
			};

			ImGui::PushID(static_cast<int>(overrideIndex));
			ImGui::TableNextRow();
			if (selected) {
				const auto rowColor = ImGui::GetColorU32(ImGuiCol_Header);
				ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, rowColor);
				ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, rowColor);
			}

			ImGui::TableSetColumnIndex(0);
			DrawTableWrappedText(locationOverride.name.c_str());
			selectOverride();

			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(locationOverride.type.c_str());
			selectOverride();

			ImGui::TableSetColumnIndex(2);
			DrawTableWrappedText(locationOverride.key.c_str());
			selectOverride();
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", locationOverride.key.c_str());
			}

			ImGui::TableSetColumnIndex(3);
			const float teleportButtonSize = ImGui::GetFrameHeight();
			const float availableWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
			const float buttonWidth = std::min(teleportButtonSize, availableWidth);
			const float buttonSpace = buttonWidth + ImGui::GetStyle().ItemSpacing.x;
			const bool inlineButton = availableWidth >= buttonSpace + ImGui::CalcTextSize("M").x;
			const float commandWidth = inlineButton ? availableWidth - buttonSpace : availableWidth;
			ImGui::AlignTextToFramePadding();
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + commandWidth);
			ImGui::TextUnformatted(GetCocLabel(locationOverride.cocCode));
			ImGui::PopTextWrapPos();
			selectOverride();
			if (auto _tt = Util::HoverTooltipWrapper()) {
				if (locationOverride.cocCode.empty()) {
					ImGui::Text("No cell EditorID was saved for this override.");
				} else {
					ImGui::Text("Console: coc %s", locationOverride.cocCode.c_str());
				}
			}
			if (inlineButton)
				ImGui::SameLine();
			const auto* teleportError = GetLocationTeleportError(locationOverride, teleportBlockReason);
			{
				const Util::DisableGuard disabled(teleportError != nullptr);
				if (ImGui::Button("##Teleport", { buttonWidth, teleportButtonSize })) {
					std::string error;
					TeleportToLocationOverride(locationOverride.key, error);
				}
				Util::DrawActionGlyph(ImGui::GetWindowDrawList(), Util::ActionGlyph::Teleport,
					ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_Text));
			}
			if (auto _tt = Util::HoverTooltipWrapper()) {
				if (teleportError)
					ImGui::TextUnformatted(teleportError);
				else
					ImGui::Text("Teleport to this saved cell: coc %s", locationOverride.cocCode.c_str());
			}

			ImGui::TableSetColumnIndex(4);
			if (ImGui::Button(a_allowEdits ? "Edit" : "View")) {
				selectedLocationOverrideKey = locationOverride.key;
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(locationOverride.cocCode.empty());
			if (ImGui::Button("Copy")) {
				const auto command = std::format("coc {}", locationOverride.cocCode);
				ImGui::SetClipboardText(command.c_str());
			}
			ImGui::EndDisabled();
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Copy the COC command saved with this override.");
			}
			ImGui::BeginDisabled(!a_allowEdits);
			if (ImGui::Button("Delete")) {
				deleteIndex = overrideIndex;
			}
			ImGui::EndDisabled();

			ImGui::PopID();
		}

		ImGui::EndTable();

		if (deleteIndex != kInvalidLocationOverrideIndex && deleteIndex < settings.locationOverrides.size()) {
			const bool deletingSelectedOverride = selectedLocationOverrideKey == settings.locationOverrides[deleteIndex].key;
			if (deletingSelectedOverride)
				ClearLocationOverrideSelection();

			settings.locationOverrides.erase(settings.locationOverrides.begin() + static_cast<std::ptrdiff_t>(deleteIndex));
			ResetWaterWindSmoothing();
			MarkLocationOverrideLookupDirty();
		}
	}

	if (auto* selectedOverride = FindLocationOverride(selectedLocationOverrideKey)) {
		MenuUI::SectionHeading(a_allowEdits ? "Edit Location Override Profile" : "View Location Override Profile");
		ImGui::TextWrapped("%s (%s, %s)", selectedOverride->name.c_str(), selectedOverride->type.c_str(), selectedOverride->key.c_str());
		DrawLocationOverrideProfileEditor(
			*selectedOverride,
			"Override Profile Values",
			a_showAdvancedControls,
			a_allowEdits,
			"Save Edit",
			true);
	} else if (!selectedLocationOverrideKey.empty()) {
		ClearLocationOverrideSelection();
	}
}

const char* AdaptiveBrightness::GetLocationTeleportBlockReason() const
{
	if (locationTeleportPending.load(std::memory_order_acquire))
		return "A teleport command is already queued.";
	return GetCellTeleportRuntimeError();
}

const char* AdaptiveBrightness::GetLocationTeleportError(const LocationOverride& a_override, const char* a_blockReason)
{
	if (const auto* error = GetCellEditorIDError(a_override.cocCode))
		return error;
	return a_blockReason;
}

bool AdaptiveBrightness::TeleportToLocationOverride(const std::string& a_key, std::string& a_error)
{
	const auto* locationOverride = FindLocationOverride(a_key);
	const auto* error = locationOverride ? GetLocationTeleportError(*locationOverride, GetLocationTeleportBlockReason()) : "No saved override matches this key.";
	if (error) {
		a_error = error;
		if (!locationTeleportPending.load(std::memory_order_acquire))
			locationTeleportStatus.store(error, std::memory_order_release);
		return false;
	}
	if (locationTeleportPending.exchange(true, std::memory_order_acq_rel)) {
		a_error = "A teleport command is already queued.";
		return false;
	}
	locationTeleportStatus.store("Teleport command queued.", std::memory_order_release);
	std::shared_ptr<CSX::Api::MainThreadDispatchClaim> dispatch;
	try {
		dispatch = std::make_shared<CSX::Api::MainThreadDispatchClaim>();
		const auto transitionFrame = globals::state->worldLoadTransitionStartFrame.load(std::memory_order_acquire);
		SKSE::GetTaskInterface()->AddTask([this, dispatch, transitionFrame, editorID = locationOverride->cocCode] {
			if (!dispatch->TryClaim())
				return;
			const SKSE::stl::scope_exit releasePending([this, dispatch] {
				dispatch->Complete();
				locationTeleportPending.store(false, std::memory_order_release);
			});
			try {
				if (globals::state && globals::state->worldLoadTransitionStartFrame.load(std::memory_order_acquire) != transitionFrame) {
					locationTeleportStatus.store("Teleport cancelled because the loaded world changed.", std::memory_order_release);
					return;
				}
				if (const auto* error = GetCellTeleportRuntimeError()) {
					locationTeleportStatus.store(error, std::memory_order_release);
					logger::warn("Visuals: skipped teleport to {}: {}", editorID, error);
					return;
				}
				RE::Console::ExecuteCommand(std::format("coc {}", editorID).c_str());
				locationTeleportStatus.store("Teleport command dispatched.", std::memory_order_release);
			} catch (const std::exception& exception) {
				locationTeleportStatus.store("Teleport command failed. See the CSX log for details.", std::memory_order_release);
				logger::error("Visuals: teleport to {} failed: {}", editorID, exception.what());
			}
		});
	} catch (const std::exception& exception) {
		if (dispatch && !dispatch->TryCancel()) {
			a_error.clear();
			return true;
		}
		locationTeleportStatus.store("Unable to queue the teleport command.", std::memory_order_release);
		locationTeleportPending.store(false, std::memory_order_release);
		a_error = "Unable to queue the teleport command.";
		logger::error("Visuals: teleport queue failed: {}", exception.what());
		return false;
	}
	a_error.clear();
	return true;
}

void AdaptiveBrightness::DrawPresets()
{
	MenuUI::DrawVisualsProfiles();
}

bool AdaptiveBrightness::ReadLegacyVisuals(const std::filesystem::path& source, json& values, std::string& error) const
{
	json document;
	if (!ReadJsonPresetFile(source, document, error))
		return false;
	try {
		auto candidate = settings;
		const bool base = FindBasePresetJson(document) != nullptr;
		const auto* locations = FindLocationOverridesJson(document);
		const bool scoped = document.contains("profile") && document.contains("scope");
		if (!base && !locations && !scoped)
			throw std::runtime_error("Choose a Visuals profile or an upstream preset pack.");
		if (base && !ApplyBasePresetJson(document, candidate, error))
			return false;
		if (locations) {
			if (!locations->is_array())
				throw std::runtime_error("Invalid saved places.");
			std::vector<LocationOverride> parsed;
			const auto stats = ParseLocationOverridesJson(*locations, parsed);
			if (stats.skipped)
				throw std::runtime_error("Some saved places are invalid. The current profile was kept.");
			if (base)
				candidate.locationOverrides = std::move(parsed);
			else
				for (auto& item : parsed) {
					auto found = std::ranges::find(candidate.locationOverrides, item.key, &LocationOverride::key);
					if (found == candidate.locationOverrides.end())
						candidate.locationOverrides.push_back(std::move(item));
					else
						*found = std::move(item);
				}
		}
		if (scoped) {
			const auto& scope = document.at("scope");
			auto profile = document.at("profile");
			MigrateLegacyProfileLighting(profile);
			MigrateLegacyProfileBloom(profile, Bloom::Profile{}, false, false);
			MigrateLegacyProfileWaterAppearance(profile, WaterAppearance::Profile{}, false);
			NormalizeJsonObjectWithDefaults(profile, json(ProfileSettings{}));
			LocationOverride item{ .key = scope.at("key").get<std::string>(), .name = scope.value("name", ""), .type = scope.at("type").get<std::string>(), .profile = profile.get<ProfileSettings>(), .layered = document.value("layered", false) };
			if (!IsValidFormKey(item.key))
				throw std::runtime_error("Invalid place in this profile.");
			NormalizeImportedLocationOverride(item);
			auto found = std::ranges::find(candidate.locationOverrides, item.key, &LocationOverride::key);
			if (found == candidate.locationOverrides.end())
				candidate.locationOverrides.push_back(std::move(item));
			else
				*found = std::move(item);
		}
		NormalizeBaseSettings(candidate);
		NormalizeLocationOverrideList(candidate.locationOverrides);
		values = candidate;
		return true;
	} catch (const std::exception& failure) {
		error = failure.what();
		return false;
	}
}

bool AdaptiveBrightness::IsRuntimeAvailable() const
{
	if (!loaded)
		return false;

	auto state = globals::state;
	if (state && state->IsMainOrLoadingMenuOpen())
		return false;

	return GetCurrentPlayerCell(RE::PlayerCharacter::GetSingleton()) != nullptr;
}

void AdaptiveBrightness::SetEnabled(bool a_enabled)
{
	if (settings.enabled == a_enabled)
		return;
	settings.enabled = a_enabled;
	ResetWaterWindSmoothing();
	SyncLocationSkyLighting();
}

bool AdaptiveBrightness::IsRuntimeEnabled() const
{
	return settings.enabled && performanceCostMeasurementEnabled && IsRuntimeAvailable();
}

float AdaptiveBrightness::GetEffectiveVolumetricClarity() const
{
	return IsRuntimeEnabled() ? AdaptiveBalanceGodray::SanitizeClarity(settings.volumetricClarity) : AdaptiveBalanceGodray::kClarityDefault;
}

VolumetricLightingTuning::Profile AdaptiveBrightness::GetEffectiveGodrayProfile(bool a_interior) const
{
	if (!IsRuntimeEnabled())
		return {};
	const auto appearance = GetEffectiveSharedLightingSettings().appearance;
	const VolumetricLightingTuning::Profile layer{
		.ShaftIntensity = appearance.godrayIntensity,
		.Opacity = appearance.godrayOpacity,
		.Saturation = appearance.godraySaturation,
		.CustomColorContribution = appearance.godrayTintAmount,
		.CustomColorRed = appearance.godrayTint.x,
		.CustomColorGreen = appearance.godrayTint.y,
		.CustomColorBlue = appearance.godrayTint.z,
	};
	return VolumetricLightingTuning::ComposeProfiles(a_interior ? settings.godrays.interior : settings.godrays.exterior, layer);
}

float AdaptiveBrightness::GetEffectiveMoonReflectionStrength() const
{
	if (!IsRuntimeEnabled() || LocationContext::Get().inInterior)
		return kMoonReflectionStrengthDefault;

	const float strength = Util::ClampFinite(settings.moonReflectionStrength,
		kMoonReflectionStrengthMin, kMoonReflectionStrengthMax, kMoonReflectionStrengthDefault);
	if (strength == kMoonReflectionStrengthDefault)
		return strength;
	if (const auto moonWeight = globals::features::skySync.GetMoonLightWeight())
		return std::lerp(kMoonReflectionStrengthDefault, strength, *moonWeight);
	const auto* sky = globals::game::sky;
	if (!sky || sky->mode.get() != RE::Sky::Mode::kFull || !sky->currentClimate)
		return kMoonReflectionStrengthDefault;
	const auto& timing = sky->currentClimate->timing;
	const float nightFactor = WetternessLightingPolicy::NightFactor(sky->currentGameHour,
		timing.sunrise.begin / 6.0f, timing.sunrise.end / 6.0f,
		timing.sunset.begin / 6.0f, timing.sunset.end / 6.0f);
	return std::lerp(kMoonReflectionStrengthDefault, strength, nightFactor);
}

AdaptiveBrightness::Profile AdaptiveBrightness::GetInteriorProfile() const
{
	const auto forms = GetCurrentLocationForms();
	const auto* location = forms.location;

	if (LocationHasAnyKeyword(location, { "LocTypeDungeon", "LocTypeMine" }))
		return Profile::Dungeon;

	if (LocationHasAnyKeyword(location, { "LocTypeDwelling" }))
		return Profile::Dwelling;

	return Profile::Interior;
}

AdaptiveBrightness::Profile AdaptiveBrightness::GetCurrentProfileForUI() const
{
	const auto location = LocationContext::Get();
	if (location.inInterior)
		return GetInteriorProfile();

	return GetExteriorNightFactor() >= 0.5f ? Profile::ExteriorNight : Profile::ExteriorDay;
}

const AdaptiveBrightness::LocationOverride* AdaptiveBrightness::GetActiveLocationOverride() const
{
	const auto& layers = GetActiveLocationLayers();
	return layers.empty() ? nullptr : layers.back();
}

const std::vector<const AdaptiveBrightness::LocationOverride*>& AdaptiveBrightness::GetActiveLocationLayers() const
{
	EnsureLocationOverrideLookup();
	const auto forms = GetCurrentLocationForms();
	const uint32_t worldspaceFormID = forms.worldspace ? forms.worldspace->GetFormID() : 0;
	const uint32_t locationFormID = forms.location ? forms.location->GetFormID() : 0;
	const uint32_t cellFormID = forms.cell ? forms.cell->GetFormID() : 0;
	if (locationLayerCache.valid &&
		locationLayerCache.lookupVersion == locationOverrideLookupVersion &&
		locationLayerCache.worldspaceFormID == worldspaceFormID &&
		locationLayerCache.locationFormID == locationFormID &&
		locationLayerCache.cellFormID == cellFormID) {
		return locationLayerCache.layers;
	}

	auto& layers = locationLayerCache.layers;
	layers.clear();
	std::unordered_set<std::string> seenKeys;
	const auto appendLayer = [&](const RE::TESForm* a_form) {
		if (!a_form)
			return;

		const auto* locationOverride = FindLocationOverride(Util::GetFormFileKey(a_form));
		if (!locationOverride)
			return;
		if (seenKeys.insert(locationOverride->key).second)
			layers.push_back(locationOverride);
	};

	Util::VisitLocationLayers(forms.worldspace, forms.location, forms.cell, appendLayer);
	locationLayerCache.worldspaceFormID = worldspaceFormID;
	locationLayerCache.locationFormID = locationFormID;
	locationLayerCache.cellFormID = cellFormID;
	locationLayerCache.lookupVersion = locationOverrideLookupVersion;
	locationLayerCache.valid = true;
	return layers;
}

const AdaptiveBrightness::LocationOverride* AdaptiveBrightness::GetActiveWorldspaceOverride() const
{
	const auto forms = GetCurrentLocationForms();
	if (!forms.cell)
		return nullptr;

	const auto overrideIndex = ResolveWorldspaceHierarchyOverrideIndex(forms.worldspace);
	if (overrideIndex == kInvalidLocationOverrideIndex || overrideIndex >= settings.locationOverrides.size())
		return nullptr;

	return &settings.locationOverrides[overrideIndex];
}

std::optional<AdaptiveBrightness::ContextProfileScope> AdaptiveBrightness::GetCurrentContextOverrideScope(
	const LocationOverride* a_locationOverride) const
{
	if (!a_locationOverride)
		return std::nullopt;
	const auto* worldspaceOverride = GetActiveWorldspaceOverride();
	if (worldspaceOverride && worldspaceOverride->key == a_locationOverride->key)
		return ContextProfileScope::Worldspace;

	const auto targets = GetCurrentLocationOverrideTargets();
	for (auto scope = kContextProfileOrder.rbegin(); scope != kContextProfileOrder.rend(); ++scope) {
		const auto* target = GetContextTarget(targets, *scope);
		if (target && target->key == a_locationOverride->key)
			return *scope;
	}

	return std::nullopt;
}

AdaptiveBrightness::CurrentLocationOverrideTargets AdaptiveBrightness::GetCurrentLocationOverrideTargets() const
{
	const auto forms = GetCurrentLocationForms();
	if (!forms.cell)
		return {};

	const auto currentProfile = GetCurrentProfileForUI();
	const auto cocCode = GetCellCocCode(forms.cell);

	const auto makeTarget = [&](const RE::TESForm* a_form, std::string_view a_type) -> std::optional<LocationOverrideTarget> {
		if (!a_form)
			return std::nullopt;

		auto key = Util::GetFormFileKey(a_form);
		if (!IsValidFormKey(key))
			return std::nullopt;

		return LocationOverrideTarget{
			.key = std::move(key),
			.name = GetFormDisplayName(a_form),
			.type = std::string(a_type),
			.cocCode = cocCode,
			.defaultProfile = currentProfile,
		};
	};

	auto worldspaceTarget = makeTarget(forms.worldspace, kOverrideTypeWorldspace);
	auto regionTarget = makeTarget(
		GetNearestLocationWithKeyword(forms.location, { "LocTypeHold" }),
		kOverrideTypeRegion);
	auto cityTarget = makeTarget(
		GetNearestLocationWithKeyword(
			forms.location,
			{ "LocTypeCity", "LocTypeTown", "LocTypeSettlement" }),
		kOverrideTypeCity);
	if (regionTarget && cityTarget && regionTarget->key == cityTarget->key)
		regionTarget.reset();
	auto locationTarget = makeTarget(forms.location, kOverrideTypeLocation);
	if (locationTarget &&
		((regionTarget && regionTarget->key == locationTarget->key) ||
			(cityTarget && cityTarget->key == locationTarget->key))) {
		locationTarget.reset();
	}

	return {
		.worldspace = worldspaceTarget,
		.region = regionTarget,
		.city = cityTarget,
		.location = locationTarget,
		.cell = makeTarget(forms.cell, kOverrideTypeCell),
	};
}

const AdaptiveBrightness::LocationOverride* AdaptiveBrightness::GetInheritedLocationOverride(
	const LocationOverrideTarget& a_target) const
{
	const auto forms = GetCurrentLocationForms();
	auto inheritedIndex = kInvalidLocationOverrideIndex;

	if (a_target.type == kOverrideTypeCell) {
		inheritedIndex = ResolveLocationHierarchyOverrideIndex(forms.location);
		if (inheritedIndex == kInvalidLocationOverrideIndex)
			inheritedIndex = ResolveWorldspaceHierarchyOverrideIndex(forms.worldspace);
	} else if (a_target.type == kOverrideTypeLocation ||
			   a_target.type == kOverrideTypeRegion ||
			   a_target.type == kOverrideTypeCity) {
		// Start above the target so a child profile cannot seed a broader scope.
		const auto* targetLocation = FindLocationInHierarchy(forms.location, a_target.key);
		inheritedIndex = ResolveLocationHierarchyOverrideIndex(
			targetLocation ? targetLocation->parentLoc : nullptr);
		if (inheritedIndex == kInvalidLocationOverrideIndex)
			inheritedIndex = ResolveWorldspaceHierarchyOverrideIndex(forms.worldspace);
	} else if (a_target.type == kOverrideTypeWorldspace) {
		inheritedIndex = ResolveWorldspaceHierarchyOverrideIndex(
			forms.worldspace ? forms.worldspace->parentWorld : nullptr);
	}

	if (inheritedIndex == kInvalidLocationOverrideIndex || inheritedIndex >= settings.locationOverrides.size())
		return nullptr;

	return &settings.locationOverrides[inheritedIndex];
}

void AdaptiveBrightness::SaveCurrentLocationOverride(const LocationOverrideTarget& a_target)
{
	if (auto* existingOverride = FindLocationOverride(a_target.key)) {
		existingOverride->name = a_target.name;
		existingOverride->type = a_target.type;
		existingOverride->cocCode = a_target.cocCode;
		ClearLocationOverrideSelection();
		selectedLocationOverrideKey = existingOverride->key;
		MarkLocationOverrideLookupDirty();
		return;
	}

	LocationOverride locationOverride;
	locationOverride.key = a_target.key;
	locationOverride.name = a_target.name;
	locationOverride.type = a_target.type;
	locationOverride.cocCode = a_target.cocCode;

	locationOverride.profile = ProfileSettings::AdjustmentDefaults();
	locationOverride.layered = true;

	selectedLocationOverrideKey = locationOverride.key;
	settings.locationOverrides.push_back(std::move(locationOverride));
	ResetLocationOverrideEdit();
	MarkLocationOverrideLookupDirty();
}

void AdaptiveBrightness::ClearLocationOverrideSelection()
{
	selectedLocationOverrideKey.clear();
	ResetLocationOverrideEdit();
}

void AdaptiveBrightness::InvalidateProfileTabSync()
{
	profileTabSyncState = {};
	contextSectionSyncKey.clear();
	contextSectionSyncInitialized = false;
	contextSectionLastDrawFrame = -1;
}

void AdaptiveBrightness::ResetLocationOverrideEdit()
{
	locationOverrideEditKey.clear();
	locationOverrideEditProfile.reset();
	locationOverrideEditSkyLighting = json::object();
}

AdaptiveBrightness::ProfileSettings* AdaptiveBrightness::GetLocationOverrideEditProfile(LocationOverride& a_locationOverride)
{
	if (locationOverrideEditKey != a_locationOverride.key || !locationOverrideEditProfile) {
		locationOverrideEditKey = a_locationOverride.key;
		locationOverrideEditProfile = a_locationOverride.profile;
		locationOverrideEditSkyLighting = a_locationOverride.skyLighting;
	}

	return locationOverrideEditProfile ? &*locationOverrideEditProfile : nullptr;
}

AdaptiveBrightness::LocationOverride* AdaptiveBrightness::FindLocationOverride(const std::string& a_key)
{
	const auto overrideIndex = FindLocationOverrideIndexByKey(a_key);
	if (overrideIndex == kInvalidLocationOverrideIndex)
		return nullptr;

	return &settings.locationOverrides[overrideIndex];
}

const AdaptiveBrightness::LocationOverride* AdaptiveBrightness::FindLocationOverride(const std::string& a_key) const
{
	const auto overrideIndex = FindLocationOverrideIndexByKey(a_key);
	if (overrideIndex == kInvalidLocationOverrideIndex)
		return nullptr;

	return &settings.locationOverrides[overrideIndex];
}

std::size_t AdaptiveBrightness::FindLocationOverrideIndexByKey(const std::string& a_key) const
{
	if (!IsValidFormKey(a_key))
		return kInvalidLocationOverrideIndex;

	EnsureLocationOverrideLookup();

	const auto it = locationOverrideLookup.find(a_key);
	if (it == locationOverrideLookup.end() || it->second >= settings.locationOverrides.size())
		return kInvalidLocationOverrideIndex;

	return it->second;
}

std::size_t AdaptiveBrightness::FindLocationOverrideIndexByForm(const RE::TESForm* a_form) const
{
	if (!a_form)
		return kInvalidLocationOverrideIndex;

	const auto key = Util::GetFormFileKey(a_form);
	return FindLocationOverrideIndexByKey(key);
}

std::size_t AdaptiveBrightness::ResolveWorldspaceHierarchyOverrideIndex(const RE::TESWorldSpace* a_worldspace) const
{
	// Parent chains are normally shallow and acyclic. The cap prevents malformed
	// plugin data from trapping the render thread in an unbounded traversal.
	std::size_t depth = 0;
	for (auto* current = a_worldspace; current && depth < kMaxOverrideHierarchyDepth; current = current->parentWorld, ++depth) {
		const auto resolvedIndex = FindLocationOverrideIndexByForm(current);
		if (resolvedIndex != kInvalidLocationOverrideIndex && resolvedIndex < settings.locationOverrides.size())
			return resolvedIndex;
	}

	return kInvalidLocationOverrideIndex;
}

std::size_t AdaptiveBrightness::ResolveLocationHierarchyOverrideIndex(const RE::BGSLocation* a_location) const
{
	std::size_t depth = 0;
	for (auto* current = a_location; current && depth < kMaxOverrideHierarchyDepth; current = current->parentLoc, ++depth) {
		const auto resolvedIndex = FindLocationOverrideIndexByForm(current);
		if (resolvedIndex != kInvalidLocationOverrideIndex)
			return resolvedIndex;
	}

	return kInvalidLocationOverrideIndex;
}

void AdaptiveBrightness::NormalizeLocationOverrides()
{
	if (NormalizeLocationOverrideList(settings.locationOverrides))
		MarkLocationOverrideLookupDirty();
}

void AdaptiveBrightness::MarkLocationOverrideLookupDirty()
{
	NotifyGrassPlacementChanged();
	SyncLocationSkyLighting();
	locationOverrideLookupDirty = true;
	locationLayerCache = {};
}

void AdaptiveBrightness::EnsureLocationOverrideLookup() const
{
	if (!locationOverrideLookupDirty)
		return;

	locationOverrideLookup.clear();
	for (std::size_t i = 0; i < settings.locationOverrides.size(); ++i) {
		const auto& locationOverride = settings.locationOverrides[i];
		if (IsValidFormKey(locationOverride.key))
			locationOverrideLookup[locationOverride.key] = i;
	}

	locationLayerCache = {};
	locationOverrideLookupDirty = false;
	++locationOverrideLookupVersion;
}

float AdaptiveBrightness::GetExteriorNightFactor() const
{
	const auto* sky = globals::game::sky;
	const float hour = sky ? WrapHour(sky->currentGameHour) : 12.0f;
	const float dayStart = WrapHour(settings.dayStartHour);
	const float nightStart = WrapHour(settings.nightStartHour);
	float dayLength = HoursSince(dayStart, nightStart);

	if (dayLength < 0.25f || dayLength > 23.75f)
		dayLength = 12.0f;

	const float nightLength = 24.0f - dayLength;
	const float hoursIntoDay = HoursSince(dayStart, hour);
	float transition = std::clamp(SafeFinite(settings.transitionHours, 1.0f), 0.0f, 4.0f);
	transition = std::min(transition, std::min(dayLength, nightLength));

	if (transition <= 0.0f)
		return hoursIntoDay < dayLength ? 0.0f : 1.0f;

	if (hoursIntoDay < dayLength) {
		const float dayFactor = SmoothStep(0.0f, transition, hoursIntoDay);
		return 1.0f - std::clamp(dayFactor, 0.0f, 1.0f);
	}

	const float nightFactor = SmoothStep(dayLength, dayLength + transition, hoursIntoDay);
	return std::clamp(nightFactor, 0.0f, 1.0f);
}

LinearLighting::Settings AdaptiveBrightness::GetNeutralLinearLightingSettings() const
{
	auto neutral = LinearLighting::Settings{};

	neutral.lightGamma = 1.0f;
	neutral.colorGamma = 1.0f;
	neutral.emitColorGamma = 1.0f;
	neutral.glowmapGamma = 1.0f;
	neutral.ambientGamma = 1.0f;
	neutral.fogGamma = 1.0f;
	neutral.fogAlphaGamma = 1.0f;
	neutral.effectGamma = 1.0f;
	neutral.effectAlphaGamma = 1.0f;
	neutral.skyGamma = 1.0f;
	neutral.cloudGamma = 1.0f;
	neutral.waterGamma = 1.0f;
	neutral.vlGamma = 1.0f;
	neutral.glowmapMult = 1.0f;
	neutral.effectLightingMult = 1.0f;

	return neutral;
}

LinearLighting::Settings AdaptiveBrightness::ApplyProfile(const LinearLighting::Settings& a_base, const ProfileSettings& a_profile) const
{
	auto out = a_base;
	const float brightness = ClampBrightness(a_profile.brightness);
	const float brightnessDelta = brightness - 1.0f;
	const float masterGammaOffset = std::clamp((1.0f - brightness) * 0.35f, -0.35f, 0.35f);

	const auto masterScale = [&](float a_weight) {
		return std::max(0.0f, 1.0f + brightnessDelta * a_weight);
	};
	const auto advancedMult = [&](float a_multiplier) {
		return a_profile.advanced ? ClampMultiplier(a_multiplier) : 1.0f;
	};
	const auto advancedOffset = [&](float a_offset) {
		return a_profile.advanced ? ClampGammaOffset(a_offset) : 0.0f;
	};

	out.emitColorMult = ClampMultiplier(out.emitColorMult * masterScale(0.35f) * advancedMult(a_profile.emitColorMult));
	out.glowmapMult = ClampMultiplier(out.glowmapMult * masterScale(0.35f) * advancedMult(a_profile.glowmapMult));
	out.effectLightingMult = ClampMultiplier(out.effectLightingMult * masterScale(0.55f) * advancedMult(a_profile.effectLightingMult));

	out.skyGamma = ClampGamma(out.skyGamma + masterGammaOffset * 0.90f + advancedOffset(a_profile.skyGammaOffset));
	out.cloudGamma = ClampGamma(out.cloudGamma + masterGammaOffset * 0.90f + advancedOffset(a_profile.cloudGammaOffset));
	out.fogGamma = ClampGamma(out.fogGamma + masterGammaOffset * 0.75f + advancedOffset(a_profile.fogGammaOffset));
	out.fogAlphaGamma = ClampGamma(out.fogAlphaGamma + masterGammaOffset * 0.50f + advancedOffset(a_profile.fogAlphaGammaOffset));
	out.waterGamma = ClampGamma(out.waterGamma + masterGammaOffset * 0.75f + ClampGammaOffset(a_profile.waterGammaOffset));
	out.vlGamma = ClampGamma(out.vlGamma + masterGammaOffset * 0.85f + advancedOffset(a_profile.vlGammaOffset));

	return out;
}

namespace
{
	bool HasAdaptiveBrightnessColorAdjustments(
		const LinearLighting::Settings& a_base,
		const LinearLighting::Settings& a_effective)
	{
		// Keep this list aligned with the fields changed by the Linear Lighting
		// ApplyProfile overload. Exact comparisons preserve the original shader
		// path for a fully neutral profile instead of evaluating identity curves.
		return a_effective.emitColorMult != a_base.emitColorMult ||
		       a_effective.glowmapMult != a_base.glowmapMult ||
		       a_effective.effectLightingMult != a_base.effectLightingMult ||
		       a_effective.skyGamma != a_base.skyGamma ||
		       a_effective.cloudGamma != a_base.cloudGamma ||
		       a_effective.fogGamma != a_base.fogGamma ||
		       a_effective.fogAlphaGamma != a_base.fogAlphaGamma ||
		       a_effective.waterGamma != a_base.waterGamma ||
		       a_effective.vlGamma != a_base.vlGamma;
	}
}

SharedLightingSettings AdaptiveBrightness::ApplyProfile(const SharedLightingSettings& a_base, const ProfileSettings& a_profile) const
{
	auto out = a_base;
	if (a_profile.advanced)
		out.appearance = AdaptiveBalanceAppearance::Compose(out.appearance, a_profile.appearance);
	const float brightness = ClampBrightness(a_profile.brightness);
	const float brightnessDelta = brightness - 1.0f;

	const auto masterScale = [&](float a_weight) {
		return std::max(0.0f, 1.0f + brightnessDelta * a_weight);
	};
	const auto advancedMult = [&](float a_multiplier) {
		return a_profile.advanced ? ClampMultiplier(a_multiplier) : 1.0f;
	};

	out.skyBrightness = ClampMultiplier(out.skyBrightness * advancedMult(a_profile.skyBrightnessMult));
	out.skySaturation = Util::ClampFinite(out.skySaturation * advancedMult(a_profile.skySaturation), 0.0f, kSkySaturationMax, 1.0f);
	out.cloudBrightness = ClampMultiplier(out.cloudBrightness * advancedMult(a_profile.cloudBrightnessMult));
	out.cloudSaturation = Util::ClampFinite(out.cloudSaturation * advancedMult(a_profile.cloudSaturation), 0.0f, kSkySaturationMax, 1.0f);
	out.fogIntensity = Util::ClampFinite(out.fogIntensity * advancedMult(a_profile.fogIntensity), 0.0f, kGlobalLightingMultiplierMax, 1.0f);
	out.sunGlareIntensity = Util::ClampFinite(out.sunGlareIntensity * advancedMult(a_profile.sunGlareIntensity), 0.0f, kGlobalLightingMultiplierMax, 1.0f);
	out.effectBrightness = Util::ClampFinite(out.effectBrightness * advancedMult(a_profile.effectBrightness), 0.0f, kGlobalSkyBrightnessMax, 1.0f);
	out.skyStaticBrightness = Util::ClampFinite(out.skyStaticBrightness * advancedMult(a_profile.skyStaticBrightness), 0.0f, kGlobalSkyBrightnessMax, 1.0f);
	const float transparency = a_profile.advanced ? Util::ClampFinite(a_profile.skyStaticTransparency, 0.0f, 1.0f, 0.0f) : 0.0f;
	out.skyStaticTransparency = 1.0f - (1.0f - out.skyStaticTransparency) * (1.0f - transparency);
	out.contrast = Util::ClampFinite(out.contrast * Util::ClampFinite(a_profile.contrast, kContrastMin, kContrastMax, 1.0f), kContrastMin, kContrastMax, 1.0f);
	out.saturation = Util::ClampFinite(out.saturation * Util::ClampFinite(a_profile.saturation, 0.0f, kSaturationMax, 1.0f), 0.0f, kSaturationMax, 1.0f);
	out.ambientMult = ClampMultiplier(out.ambientMult * masterScale(0.95f) * advancedMult(a_profile.ambientMult));
	out.directionalLightMult = ClampMultiplier(out.directionalLightMult * masterScale(0.70f) * advancedMult(a_profile.directionalLightMult));

	const float pointLightBrightness = masterScale(0.75f);
	const float pointLightSaturation = a_profile.advanced ? Util::ClampFinite(a_profile.pointLightSaturation, 0.0f, kSaturationMax, 1.0f) : 1.0f;
	out.pointLightSaturation = Util::ClampFinite(out.pointLightSaturation * pointLightSaturation, 0.0f, kSaturationMax, 1.0f);
	const float pointLightCurve = a_profile.advanced ? Util::ClampFinite(a_profile.pointLightCurve, kPointLightCurveMin, kPointLightCurveMax, 1.0f) : 1.0f;
	out.pointLightCurve = Util::ClampFinite(out.pointLightCurve * pointLightCurve, kPointLightCurveMin, kPointLightCurveMax, 1.0f);
	const float fireIntensity = a_profile.advanced ? Util::ClampFinite(a_profile.fireIntensity, 0.0f, kGlobalLightingMultiplierMax, 1.0f) : 1.0f;
	const float fireSaturation = a_profile.advanced ? Util::ClampFinite(a_profile.fireSaturation, 0.0f, kSaturationMax, 1.0f) : 1.0f;
	const float fireCurve = a_profile.advanced ? Util::ClampFinite(a_profile.fireCurve, kFireCurveMin, kFireCurveMax, 1.0f) : 1.0f;
	out.fireIntensity = Util::ClampFinite(out.fireIntensity * fireIntensity, 0.0f, kGlobalLightingMultiplierMax, 1.0f);
	out.fireSaturation = Util::ClampFinite(out.fireSaturation * fireSaturation, 0.0f, kSaturationMax, 1.0f);
	out.fireCurve = Util::ClampFinite(out.fireCurve * fireCurve, kFireCurveMin, kFireCurveMax, 1.0f);
	out.pointLightMult = ClampMultiplier(
		out.pointLightMult * pointLightBrightness * advancedMult(a_profile.pointLightMult));
	out.linearPointLightMult = ClampMultiplier(
		out.linearPointLightMult * pointLightBrightness * advancedMult(a_profile.linearPointLightMult));
	out.spotlightMult = ClampMultiplier(out.spotlightMult * advancedMult(a_profile.spotlightMult));
	out.linearSpotlightMult = ClampMultiplier(out.linearSpotlightMult * advancedMult(a_profile.linearSpotlightMult));
	out.omnidirectionalBulbMult = ClampMultiplier(
		out.omnidirectionalBulbMult * advancedMult(a_profile.omnidirectionalBulbMult));
	out.linearOmnidirectionalBulbMult = ClampMultiplier(
		out.linearOmnidirectionalBulbMult * advancedMult(a_profile.linearOmnidirectionalBulbMult));

	return out;
}

Bloom::Profile AdaptiveBrightness::ApplyProfile(
	const Bloom::Profile& a_base,
	const ProfileSettings& a_profile) const
{
	auto base = a_base;
	auto layer = a_profile.bloom;
	Bloom::SanitizeProfile(base);
	Bloom::SanitizeProfile(layer);
	const Bloom::Profile identity{};

	Bloom::Profile out{
		base.EnhancementIntensity + layer.EnhancementIntensity,
		ApplyRelativeValue(base.HaloRadius, layer.HaloRadius, identity.HaloRadius),
		ApplyRelativeValue(base.HaloSpread, layer.HaloSpread, identity.HaloSpread),
		ApplyRelativeValue(base.BloomSaturation, layer.BloomSaturation, identity.BloomSaturation),
		{ ApplyRelativeValue(base.BloomTint.x, layer.BloomTint.x, identity.BloomTint.x),
			ApplyRelativeValue(base.BloomTint.y, layer.BloomTint.y, identity.BloomTint.y),
			ApplyRelativeValue(base.BloomTint.z, layer.BloomTint.z, identity.BloomTint.z) },
		ApplyRelativeValue(base.CompressionThreshold, layer.CompressionThreshold, identity.CompressionThreshold),
		ApplyRelativeValue(base.CompressionCeiling, layer.CompressionCeiling, identity.CompressionCeiling)
	};
	Bloom::SanitizeProfile(out);
	return out;
}

WaterAppearance::Profile AdaptiveBrightness::ApplyProfile(
	const WaterAppearance::Profile& a_base,
	const ProfileSettings& a_profile) const
{
	auto base = a_base;
	auto layer = a_profile.water;
	WaterAppearance::SanitizeProfile(base);
	WaterAppearance::SanitizeProfile(layer);
	const WaterAppearance::Profile identity{};

	WaterAppearance::Profile out{
		ApplyRelativeValue(base.WaterBrightness, layer.WaterBrightness, identity.WaterBrightness),
		ApplyRelativeValue(base.GlobalReflectionAmount, layer.GlobalReflectionAmount, identity.GlobalReflectionAmount),
		ApplyRelativeValue(base.RefractionAmount, layer.RefractionAmount, identity.RefractionAmount),
		ApplyRelativeValue(base.SunSpecularMultiplier, layer.SunSpecularMultiplier, identity.SunSpecularMultiplier),
		ApplyRelativeValue(base.WaveAmplitude, layer.WaveAmplitude, identity.WaveAmplitude),
		ApplyRelativeValue(base.FresnelMin, layer.FresnelMin, identity.FresnelMin),
		ApplyRelativeValue(base.FresnelMax, layer.FresnelMax, identity.FresnelMax),
		ApplyRelativeValue(base.Muddiness, layer.Muddiness, identity.Muddiness),
		ApplyRelativeValue(base.CausticsStrength, layer.CausticsStrength, identity.CausticsStrength),
		ApplyRelativeValue(base.CausticsTiling, layer.CausticsTiling, identity.CausticsTiling),
		ApplyRelativeValue(base.CausticsSpeed, layer.CausticsSpeed, identity.CausticsSpeed),
		ApplyRelativeValue(base.CausticsDispersion, layer.CausticsDispersion, identity.CausticsDispersion),
		ApplyRelativeValue(base.ParallaxStrength, layer.ParallaxStrength, identity.ParallaxStrength),
		static_cast<int>(std::lround(ApplyRelativeValue(static_cast<float>(base.ParallaxQuality), static_cast<float>(layer.ParallaxQuality), static_cast<float>(identity.ParallaxQuality))))
	};
	WaterAppearance::SanitizeProfile(out);
	return out;
}

AdaptiveBrightness::WaterWindSettings AdaptiveBrightness::ApplyProfile(
	const WaterWindSettings& a_base,
	const ProfileSettings& a_profile) const
{
	auto out = a_base;
	auto layer = a_profile.waterWind;
	SanitizeWaterWindSettings(out);
	SanitizeWaterWindSettings(layer);
	if (layer.overrideEnabled)
		out.enabled = layer.enabled;
	out.overrideEnabled = true;
	out.calmWaveMultiplier *= layer.calmWaveMultiplier;
	out.strongWindWaveMultiplier *= layer.strongWindWaveMultiplier;
	SanitizeWaterWindSettings(out);
	return out;
}

LinearLighting::Settings AdaptiveBrightness::LerpSettings(const LinearLighting::Settings& a_a, const LinearLighting::Settings& a_b, float a_t) const
{
	auto out = a_a;
	const float t = std::clamp(SafeFinite(a_t, 0.0f), 0.0f, 1.0f);
	const auto lerp = [&](float a_start, float a_end) {
		return std::lerp(a_start, a_end, t);
	};

	out.lightGamma = lerp(a_a.lightGamma, a_b.lightGamma);
	out.colorGamma = lerp(a_a.colorGamma, a_b.colorGamma);
	out.emitColorGamma = lerp(a_a.emitColorGamma, a_b.emitColorGamma);
	out.glowmapGamma = lerp(a_a.glowmapGamma, a_b.glowmapGamma);
	out.ambientGamma = lerp(a_a.ambientGamma, a_b.ambientGamma);
	out.fogGamma = lerp(a_a.fogGamma, a_b.fogGamma);
	out.fogAlphaGamma = lerp(a_a.fogAlphaGamma, a_b.fogAlphaGamma);
	out.effectGamma = lerp(a_a.effectGamma, a_b.effectGamma);
	out.effectAlphaGamma = lerp(a_a.effectAlphaGamma, a_b.effectAlphaGamma);
	out.skyGamma = lerp(a_a.skyGamma, a_b.skyGamma);
	out.cloudGamma = lerp(a_a.cloudGamma, a_b.cloudGamma);
	out.waterGamma = lerp(a_a.waterGamma, a_b.waterGamma);
	out.vlGamma = lerp(a_a.vlGamma, a_b.vlGamma);
	out.vanillaDiffuseColorMult = lerp(a_a.vanillaDiffuseColorMult, a_b.vanillaDiffuseColorMult);
	out.ambientMult = lerp(a_a.ambientMult, a_b.ambientMult);
	out.emitColorMult = lerp(a_a.emitColorMult, a_b.emitColorMult);
	out.glowmapMult = lerp(a_a.glowmapMult, a_b.glowmapMult);
	out.effectLightingMult = lerp(a_a.effectLightingMult, a_b.effectLightingMult);
	out.membraneEffectMult = lerp(a_a.membraneEffectMult, a_b.membraneEffectMult);
	out.bloodEffectMult = lerp(a_a.bloodEffectMult, a_b.bloodEffectMult);
	out.projectedEffectMult = lerp(a_a.projectedEffectMult, a_b.projectedEffectMult);
	out.deferredEffectMult = lerp(a_a.deferredEffectMult, a_b.deferredEffectMult);
	out.otherEffectMult = lerp(a_a.otherEffectMult, a_b.otherEffectMult);

	return out;
}

SharedLightingSettings AdaptiveBrightness::LerpSettings(const SharedLightingSettings& a_a, const SharedLightingSettings& a_b, float a_t) const
{
	auto out = a_a;
	const float t = std::clamp(SafeFinite(a_t, 0.0f), 0.0f, 1.0f);
	const auto lerp = [&](float a_start, float a_end) {
		return std::lerp(a_start, a_end, t);
	};

	out.skyBrightness = lerp(a_a.skyBrightness, a_b.skyBrightness);
	out.skySaturation = lerp(a_a.skySaturation, a_b.skySaturation);
	out.cloudBrightness = lerp(a_a.cloudBrightness, a_b.cloudBrightness);
	out.cloudSaturation = lerp(a_a.cloudSaturation, a_b.cloudSaturation);
	out.fogIntensity = lerp(a_a.fogIntensity, a_b.fogIntensity);
	out.sunGlareIntensity = lerp(a_a.sunGlareIntensity, a_b.sunGlareIntensity);
	out.effectBrightness = lerp(a_a.effectBrightness, a_b.effectBrightness);
	out.skyStaticBrightness = lerp(a_a.skyStaticBrightness, a_b.skyStaticBrightness);
	out.skyStaticTransparency = lerp(a_a.skyStaticTransparency, a_b.skyStaticTransparency);
	out.contrast = lerp(a_a.contrast, a_b.contrast);
	out.saturation = lerp(a_a.saturation, a_b.saturation);
	out.ambientMult = lerp(a_a.ambientMult, a_b.ambientMult);
	out.directionalLightMult = lerp(a_a.directionalLightMult, a_b.directionalLightMult);
	out.pointLightMult = lerp(a_a.pointLightMult, a_b.pointLightMult);
	out.pointLightSaturation = lerp(a_a.pointLightSaturation, a_b.pointLightSaturation);
	out.pointLightCurve = lerp(a_a.pointLightCurve, a_b.pointLightCurve);
	out.fireIntensity = lerp(a_a.fireIntensity, a_b.fireIntensity);
	out.fireSaturation = lerp(a_a.fireSaturation, a_b.fireSaturation);
	out.fireCurve = lerp(a_a.fireCurve, a_b.fireCurve);
	out.appearance = AdaptiveBalanceAppearance::Lerp(a_a.appearance, a_b.appearance, t);
	out.linearPointLightMult = lerp(a_a.linearPointLightMult, a_b.linearPointLightMult);
	out.spotlightMult = lerp(a_a.spotlightMult, a_b.spotlightMult);
	out.linearSpotlightMult = lerp(a_a.linearSpotlightMult, a_b.linearSpotlightMult);
	out.omnidirectionalBulbMult = lerp(a_a.omnidirectionalBulbMult, a_b.omnidirectionalBulbMult);
	out.linearOmnidirectionalBulbMult = lerp(a_a.linearOmnidirectionalBulbMult, a_b.linearOmnidirectionalBulbMult);

	return out;
}

AdaptiveBrightness::EffectiveLinearLightingSettings AdaptiveBrightness::GetEffectiveLinearLightingSettings(
	const LinearLighting::Settings& a_linearLightingSettings,
	bool a_linearLightingEnabled) const
{
	auto baseSettings = a_linearLightingEnabled ? a_linearLightingSettings : GetNeutralLinearLightingSettings();
	baseSettings.cloudGamma = baseSettings.skyGamma;
	const bool runtimeAvailable = IsRuntimeEnabled();
	auto layeredBase = baseSettings;
	if (runtimeAvailable)
		layeredBase = ApplyProfile(layeredBase, settings.globalProfile);
	auto effectiveSettings = layeredBase;

	if (runtimeAvailable) {
		const auto activeProfiles = GetActiveProfileBlend();
		const auto& locationLayers = GetActiveLocationLayers();
		const auto branches = ComposeProfileBranches(
			layeredBase,
			activeProfiles,
			locationLayers,
			[this](const auto& a_base, const auto& a_layer) { return ApplyProfile(a_base, a_layer); },
			GetActiveWeatherProfile());
		effectiveSettings = branches.to ?
		                        LerpSettings(branches.from, *branches.to, branches.factor) :
		                        branches.from;
		if (branches.to && !LocationContext::Get().inInterior) {
			const float weight = std::lerp(branches.factor, 1.0f, globals::features::skySync.GetLightingState().volumetricNight);
			effectiveSettings.vlGamma = std::lerp(branches.from.vlGamma, branches.to->vlGamma, weight);
		}
	}

	return {
		.settings = effectiveSettings,
		.hasColorAdjustments = HasAdaptiveBrightnessColorAdjustments(baseSettings, effectiveSettings)
	};
}

SharedLightingSettings AdaptiveBrightness::GetEffectiveSharedLightingSettings() const
{
	return GetEffectiveSharedLightingSettingsForWeather(std::nullopt);
}

SharedLightingSettings AdaptiveBrightness::GetEffectiveSharedLightingSettingsForWeather(std::optional<const ProfileSettings*> weather) const
{
	SharedLightingSettings neutralSettings{};
	SanitizeSharedLightingSettings(neutralSettings);
	const bool runtimeAvailable = IsRuntimeEnabled();
	auto layeredBase = neutralSettings;
	if (runtimeAvailable)
		layeredBase = ApplyProfile(layeredBase, settings.globalProfile);
	auto effectiveSettings = layeredBase;

	if (runtimeAvailable) {
		const auto activeProfiles = GetActiveProfileBlend();
		const auto& locationLayers = GetActiveLocationLayers();
		const auto branches = ComposeProfileBranches(
			layeredBase,
			activeProfiles,
			locationLayers,
			[this](const auto& a_base, const auto& a_layer) { return ApplyProfile(a_base, a_layer); },
			weather ? *weather : GetActiveWeatherProfile());
		effectiveSettings = branches.to ?
		                        LerpSettings(branches.from, *branches.to, branches.factor) :
		                        branches.from;
		if (branches.to && !LocationContext::Get().inInterior) {
			const auto skyLighting = globals::features::skySync.GetLightingState();
			if (skyLighting.lightNight == 0.0f && skyLighting.moonNight == 0.0f && skyLighting.volumetricNight == 0.0f)
				return effectiveSettings;
			const auto& from = branches.from;
			const auto& to = *branches.to;
			const auto blend = [&](float AdaptiveBalanceAppearanceSettings::* field, float weight) {
				effectiveSettings.appearance.*field = std::lerp(from.appearance.*field, to.appearance.*field, weight);
			};
			if (skyLighting.lightNight > 0.0f) {
				const float weight = std::lerp(branches.factor, 1.0f, skyLighting.lightNight);
				effectiveSettings.directionalLightMult = std::lerp(from.directionalLightMult, to.directionalLightMult, weight);
				for (const auto field : { &AdaptiveBalanceAppearanceSettings::directionalGammaOffset,
						 &AdaptiveBalanceAppearanceSettings::directionalSaturation, &AdaptiveBalanceAppearanceSettings::directionalCurve })
					blend(field, weight);
				const auto& a = from.appearance.directionalTint;
				const auto& b = to.appearance.directionalTint;
				effectiveSettings.appearance.directionalTint = { std::lerp(a.x, b.x, weight), std::lerp(a.y, b.y, weight), std::lerp(a.z, b.z, weight) };
			}
			if (skyLighting.moonNight > 0.0f)
				blend(&AdaptiveBalanceAppearanceSettings::moonCurve, std::lerp(branches.factor, 1.0f, skyLighting.moonNight));
			if (skyLighting.volumetricNight > 0.0f) {
				const float weight = std::lerp(branches.factor, 1.0f, skyLighting.volumetricNight);
				for (const auto field : { &AdaptiveBalanceAppearanceSettings::godrayIntensity, &AdaptiveBalanceAppearanceSettings::godrayOpacity,
						 &AdaptiveBalanceAppearanceSettings::godrayTintAmount, &AdaptiveBalanceAppearanceSettings::godraySaturation,
						 &AdaptiveBalanceAppearanceSettings::volumetricIntensity, &AdaptiveBalanceAppearanceSettings::volumetricSaturation })
					blend(field, weight);
				effectiveSettings.appearance.godrayTint = AdaptiveBalanceAppearance::LerpGodrayTint(
					from.appearance, to.appearance, weight, effectiveSettings.appearance.godrayTintAmount);
			}
		}
	}

	return effectiveSettings;
}

Bloom::Settings AdaptiveBrightness::GetEffectiveBloomSettings() const
{
	if (!IsRuntimeEnabled() || !settings.bloomEnabled)
		return Bloom::GetCommonBufferData(Bloom::Profile{}, 0.0f);

	const auto& globalBloom = settings.globalProfile.bloom;

	const auto activeProfiles = GetActiveProfileBlend();
	const auto& locationLayers = GetActiveLocationLayers();
	const auto branches = ComposeProfileBranches(
		globalBloom,
		activeProfiles,
		locationLayers,
		[this](const auto& a_base, const auto& a_layer) { return ApplyProfile(a_base, a_layer); },
		GetActiveWeatherProfile());
	const auto effectiveProfile = branches.to ?
	                                  Bloom::LerpProfiles(branches.from, *branches.to, branches.factor) :
	                                  branches.from;
	return Bloom::GetCommonBufferData(effectiveProfile, 1.0f);
}

WaterAppearance::Settings AdaptiveBrightness::GetEffectiveWaterAppearanceSettings() const
{
	if (!IsRuntimeEnabled()) {
		ResetWaterWindSmoothing();
		return WaterAppearance::GetCommonBufferData(WaterAppearance::Profile{});
	}

	const auto& globalProfile = settings.globalProfile;
	const auto applyWind = [&](WaterAppearance::Profile water, const WaterWindSettings& waterWind) {
		if (waterWind.enabled) {
			water.WaveAmplitude *= GetWaterWindWaveMultiplier(waterWind, GetSmoothedWaterWindSpeed());
			WaterAppearance::SanitizeProfile(water);
		}
		return water;
	};

	struct WaterLayerState
	{
		WaterAppearance::Profile appearance;
		WaterWindSettings wind;
	};
	const WaterLayerState globalWater{
		.appearance = globalProfile.water,
		.wind = globalProfile.waterWind,
	};
	const auto activeProfiles = GetActiveProfileBlend();
	const auto& locationLayers = GetActiveLocationLayers();
	const auto branches = ComposeProfileBranches(
		globalWater,
		activeProfiles,
		locationLayers,
		[this](const WaterLayerState& a_base, const ProfileSettings& a_layer) {
			return WaterLayerState{
				.appearance = ApplyProfile(a_base.appearance, a_layer),
				.wind = ApplyProfile(a_base.wind, a_layer),
			};
		},
		GetActiveWeatherProfile());
	auto effectiveProfile = applyWind(branches.from.appearance, branches.from.wind);
	if (branches.to) {
		const auto toProfile = applyWind(branches.to->appearance, branches.to->wind);
		effectiveProfile = WaterAppearance::LerpProfiles(effectiveProfile, toProfile, branches.factor);
	}

	return WaterAppearance::GetCommonBufferData(effectiveProfile);
}

float AdaptiveBrightness::GetSmoothedWaterWindSpeed() const
{
	if (LocationContext::Get().inInterior) {
		ResetWaterWindSmoothing();
		return 0.0f;
	}

	float targetWindSpeed = 0.0f;
	auto* sky = globals::game::sky ? globals::game::sky : RE::Sky::GetSingleton();
	if (sky) {
		if (std::isfinite(sky->windSpeed)) {
			targetWindSpeed = std::clamp(sky->windSpeed, 0.0f, 1.0f);
		} else if (sky->currentWeather) {
			targetWindSpeed = Util::Units::WindRawToNormalized(sky->currentWeather->data.windSpeed);
		}
	}

	auto* state = globals::state;
	if (!state) {
		smoothedWaterWindSpeed = targetWindSpeed;
		waterWindSmoothingInitialized = true;
		return targetWindSpeed;
	}

	const uint32_t currentFrame = state->frameCountAtomic.load(std::memory_order_relaxed);
	if (!waterWindSmoothingInitialized) {
		smoothedWaterWindSpeed = targetWindSpeed;
		smoothedWaterWindFrame = currentFrame;
		waterWindSmoothingInitialized = true;
	} else if (currentFrame != smoothedWaterWindFrame) {
		// Feature data can be assembled more than once per render frame.
		const float frameTime = std::clamp(
			SafeFinite(RE::GetSecondsSinceLastFrame(), 0.0f),
			0.0f,
			kMaxWaterWindSmoothingFrameTime);
		const float blend = 1.0f - std::exp(-frameTime / kWaterWindSmoothingSeconds);
		smoothedWaterWindSpeed = std::lerp(smoothedWaterWindSpeed, targetWindSpeed, blend);
		smoothedWaterWindFrame = currentFrame;
	}

	return std::clamp(SafeFinite(smoothedWaterWindSpeed, targetWindSpeed), 0.0f, 1.0f);
}

void AdaptiveBrightness::ResetWaterWindSmoothing() const
{
	smoothedWaterWindSpeed = 0.0f;
	smoothedWaterWindFrame = 0;
	waterWindSmoothingInitialized = false;
}

AdaptiveBrightness::PerFrameData AdaptiveBrightness::GetCommonBufferData() const
{
	const auto effectiveSettings = GetEffectiveSharedLightingSettings();
	commonBufferNeedsVanillaPointLights = UsesClassifiedPointLightMultipliers(effectiveSettings);

	PerFrameData data{};
	data.skyBrightness = effectiveSettings.skyBrightness;
	data.skySaturation = effectiveSettings.skySaturation;
	data.cloudBrightness = effectiveSettings.cloudBrightness;
	data.cloudSaturation = effectiveSettings.cloudSaturation;
	data.fogIntensity = effectiveSettings.fogIntensity;
	data.sunGlareIntensity = effectiveSettings.sunGlareIntensity;
	data.useAmbientEffectLighting = IsRuntimeEnabled() && settings.useAmbientEffectLighting;
	data.skyStaticTransparency = effectiveSettings.skyStaticTransparency;
	data.effectBrightness = effectiveSettings.effectBrightness;
	data.skyStaticBrightness = effectiveSettings.skyStaticBrightness;
	data.contrast = effectiveSettings.contrast;
	data.saturation = effectiveSettings.saturation;
	data.ambientMult = effectiveSettings.ambientMult;
	data.directionalLightMult = effectiveSettings.directionalLightMult;
	data.pointLightMult = effectiveSettings.pointLightMult;
	data.pointLightSaturation = effectiveSettings.pointLightSaturation;
	data.pointLightCurve = effectiveSettings.pointLightCurve;
	data.moonReflectionStrength = GetEffectiveMoonReflectionStrength();
	data.fireIntensity = effectiveSettings.fireIntensity;
	data.fireSaturation = effectiveSettings.fireSaturation;
	data.fireCurve = effectiveSettings.fireCurve;
	data.appearance = effectiveSettings.appearance;
	data.imageSpaceTintAmount = ImageSpaceTint::kNativeAmount;
	if (settings.imageSpaceTint.enabled && IsRuntimeEnabled()) {
		auto tint = settings.imageSpaceTint;
		ImageSpaceTint::Sanitize(tint);
		data.imageSpaceTintColor = { tint.color[0], tint.color[1], tint.color[2] };
		data.imageSpaceTintAmount = tint.amount;
	}
	AdaptiveBalanceAppearance::PreparePointLightColors(data.appearance,
		!CSX::Diagnostics::PerformanceCosts::ReferenceEnabled(CSX::Diagnostics::PerformanceCosts::Point::PointLightComposition));
	data.linearPointLightMult = effectiveSettings.linearPointLightMult;
	data.spotlightMult = effectiveSettings.spotlightMult;
	data.linearSpotlightMult = effectiveSettings.linearSpotlightMult;
	data.omnidirectionalBulbMult = effectiveSettings.omnidirectionalBulbMult;
	data.linearOmnidirectionalBulbMult = effectiveSettings.linearOmnidirectionalBulbMult;
	return data;
}

bool AdaptiveBrightness::NeedsVanillaPointLightData() const
{
	if (!loaded)
		return false;

	if (globals::features::linearLighting.IsRuntimeEnabled())
		return true;

	return commonBufferNeedsVanillaPointLights;
}

void AdaptiveBrightness::UpdateVanillaPointLightData(
	RE::BSRenderPass* a_pass,
	uint32_t a_lightCount,
	uint32_t a_bufferRegister)
{
	if (!vanillaPointLightCB || !globals::d3d::context || !a_pass || !a_pass->sceneLights)
		return;

	VanillaPointLightData data{};
	const uint32_t lightCount = std::min(a_lightCount, kMaxVanillaPointLights);
#if defined(_MSC_VER)
	__try
#endif
	{
		for (uint32_t lightIndex = 0; lightIndex < lightCount; ++lightIndex) {
			const uint32_t sceneLightIndex = lightIndex + kFirstPointLightSceneIndex;
			if (sceneLightIndex >= a_pass->numLights)
				break;

			auto* bsLight = a_pass->sceneLights[sceneLightIndex];
			if (!bsLight)
				continue;

			auto* niLight = bsLight->light.get();
			auto pointLightFlags = PointLightFlags::GetVanillaPointLightFlags(bsLight, niLight);
			if (!globals::features::inverseSquareLighting.IsEnabled())
				pointLightFlags &= ~PointLightFlags::ToMask(PointLightFlags::Flags::Linear);
			data.pointLightFlags[lightIndex] = pointLightFlags;
		}
	}
#if defined(_MSC_VER)
	__except (1) {
		// A fault invalidates the batch, including its already-classified prefix.
		data = {};
		static std::atomic_bool loggedRecovery{ false };
		if (!loggedRecovery.exchange(true, std::memory_order_relaxed))
			logger::warn("[AdaptiveBalance] Invalid scene light; uploading neutral point-light classification (further warnings suppressed)");
	}
#endif

	vanillaPointLightCB->Update(data);

	ID3D11Buffer* buffer = vanillaPointLightCB->CB();
	globals::d3d::context->PSSetConstantBuffers(a_bufferRegister, 1, &buffer);
}

const AdaptiveBrightness::ProfileSettings* AdaptiveBrightness::GetActiveWeatherProfile() const
{
	if (!WeatherManager::GetSingleton()->HasActiveVariablesForFeature(kFeatureShortName))
		return nullptr;
	const auto* sky = globals::game::sky;
	return !LocationContext::Get().inInterior && sky && sky->mode.get() == RE::Sky::Mode::kFull && sky->currentWeather ?
	           &weatherProfile :
	           nullptr;
}

AdaptiveBrightness::ActiveProfileBlend AdaptiveBrightness::GetActiveProfileBlend() const
{
	const auto location = LocationContext::Get();

	if (location.inInterior) {
		const auto profile = GetInteriorProfile();
		const auto* profileSettings = &settings.profiles[ProfileIndex(profile)];
		return { .from = profileSettings, .to = profileSettings, .factor = 0.0f };
	}

	return {
		.from = &settings.profiles[ProfileIndex(Profile::ExteriorDay)],
		.to = &settings.profiles[ProfileIndex(Profile::ExteriorNight)],
		.factor = GetExteriorNightFactor()
	};
}

std::string AdaptiveBrightness::GetContextLabel() const
{
	constexpr auto displayName = kFeatureDisplayName;

	if (!settings.enabled)
		return std::format("{} is disabled.", displayName);

	if (!IsRuntimeEnabled())
		return std::format("{} is inactive in the current menu or while the feature is unloaded.", displayName);

	if (const auto* locationOverride = GetActiveLocationOverride()) {
		return std::format("Current override: {} ({})", locationOverride->name, locationOverride->type);
	}

	const auto location = LocationContext::Get();
	if (location.inInterior) {
		return std::format("Current profile: {}", GetProfileName(GetCurrentProfileForUI()));
	}

	const float nightFactor = GetExteriorNightFactor();
	const auto dominantProfile = GetCurrentProfileForUI();
	return std::format("Current profile: {} ({:.0f}% night blend)", GetProfileName(dominantProfile), nightFactor * 100.0f);
}

namespace
{
	constexpr std::array weatherColorTypes{
		RE::TESWeather::ColorTypes::kSkyUpper, RE::TESWeather::ColorTypes::kSkyLower,
		RE::TESWeather::ColorTypes::kHorizon, RE::TESWeather::ColorTypes::kEffectLighting,
		RE::TESWeather::ColorTypes::kSkyStatics
	};

	std::array<WeatherColorGrading::Grade, 5> GetWeatherColorGrades(const SharedLightingSettings& lighting)
	{
		const auto& a = lighting.appearance;
		const auto grade = [](float scale, float curve, float3 tint) {
			return WeatherColorGrading::Sanitize({ scale, curve, { tint.x, tint.y, tint.z } });
		};
		return { grade(a.skyTopIntensity, a.skyTopCurve, a.skyTopTint),
			grade(a.skyMiddleIntensity, a.skyMiddleCurve, a.skyMiddleTint),
			grade(a.skyHorizonIntensity, a.skyHorizonCurve, a.skyHorizonTint),
			WeatherColorGrading::Sanitize({ lighting.effectBrightness }, 2.0f),
			WeatherColorGrading::Sanitize({ lighting.skyStaticBrightness }, 2.0f) };
	}

	AdaptiveBrightness::ProfileSettings WeatherColorProfile(const std::array<WeatherColorGrading::Grade, 5>& grades)
	{
		auto profile = AdaptiveBrightness::ProfileSettings::WeatherDefaults();
		auto& a = profile.appearance;
		a.skyTopIntensity = grades[0].scale;
		a.skyTopCurve = grades[0].curve;
		a.skyTopTint = { grades[0].tint[0], grades[0].tint[1], grades[0].tint[2] };
		a.skyMiddleIntensity = grades[1].scale;
		a.skyMiddleCurve = grades[1].curve;
		a.skyMiddleTint = { grades[1].tint[0], grades[1].tint[1], grades[1].tint[2] };
		a.skyHorizonIntensity = grades[2].scale;
		a.skyHorizonCurve = grades[2].curve;
		a.skyHorizonTint = { grades[2].tint[0], grades[2].tint[1], grades[2].tint[2] };
		profile.effectBrightness = grades[3].scale;
		profile.skyStaticBrightness = grades[4].scale;
		return profile;
	}

	RE::NiColor BlendWeatherColor(const RE::Sky* sky, const RE::TESWeather* weather,
		RE::TESWeather::ColorType type, RE::TESWeather::ColorTime first,
		RE::TESWeather::ColorTime second, float firstWeight)
	{
		RE::Sky::COLOR_BLEND blend{};
		blend.RGBVal[0] = weather->colorData[type][first];
		blend.RGBVal[1] = weather->colorData[type][second];
		blend.blend[0] = firstWeight;
		blend.blend[1] = 1.0f - firstWeight;
		RE::NiColor result;
		static REL::Relocation<decltype(&RE::Sky::SetColor)> setColor{ REL::VariantID(25691, 26238, 0x3C4050) };
		setColor(sky, result, &blend, 0.0f);
		return result;
	}
}

void AdaptiveBrightness::RegisterWeatherColorReaders(WeatherVariables::FeatureWeatherRegistry& registry)
{
	weatherColorReaders.clear();
	{
		std::scoped_lock lock(weatherColorMutex);
		weatherColorEndpoints = {};
	}
	constexpr std::array<std::string_view, kWeatherColorVariableCount> names{
		"appearance.skyTopIntensity", "appearance.skyTopCurve", "appearance.skyTopTint",
		"appearance.skyMiddleIntensity", "appearance.skyMiddleCurve", "appearance.skyMiddleTint",
		"appearance.skyHorizonIntensity", "appearance.skyHorizonCurve", "appearance.skyHorizonTint",
		"effectBrightness", "skyStaticBrightness"
	};
	for (const auto& variable : registry.GetVariables()) {
		const auto name = variable->GetName();
		const auto found = std::ranges::find(names, name);
		if (found == names.end())
			continue;
		const auto index = static_cast<std::size_t>(found - names.begin());
		const auto slot = index < 9 ? index / 3 : index - 6;
		if (index < 9 && index % 3 == 2) {
			const auto typed = std::dynamic_pointer_cast<WeatherVariables::Float3Variable>(variable);
			if (!typed)
				throw std::logic_error("Weather colour tint registration has an incompatible type");
			weatherColorReaders.emplace_back([typed, name, slot](const json& target, WeatherColorLayer& from, WeatherColorLayer& to) {
				const auto it = target.find(name);
				const json missing;
				const auto [a, b] = typed->ResolveTransitionEndpoints(it == target.end() ? missing : *it);
				from[slot].tint = { a.x, a.y, a.z };
				to[slot].tint = { b.x, b.y, b.z };
			});
		} else {
			const auto typed = std::dynamic_pointer_cast<WeatherVariables::FloatVariable>(variable);
			if (!typed)
				throw std::logic_error("Weather colour scalar registration has an incompatible type");
			const bool curve = index < 9 && index % 3 == 1;
			weatherColorReaders.emplace_back([typed, name, slot, curve](const json& target, WeatherColorLayer& from, WeatherColorLayer& to) {
				const auto it = target.find(name);
				const json missing;
				const auto [a, b] = typed->ResolveTransitionEndpoints(it == target.end() ? missing : *it);
				(curve ? from[slot].curve : from[slot].scale) = a;
				(curve ? to[slot].curve : to[slot].scale) = b;
			});
		}
	}
	if (weatherColorReaders.size() != names.size())
		throw std::logic_error("Weather colour transition registrations are incomplete");
}

void AdaptiveBrightness::OnWeatherTransitionUpdated(RE::TESWeather* source, RE::TESWeather* target, const json& targetSettings)
{
	WeatherColorEndpoints endpoints;
	try {
		if (source && target && source != target && weatherColorReaders.size() == kWeatherColorVariableCount) {
			endpoints.source = source;
			endpoints.target = target;
			for (const auto& read : weatherColorReaders)
				read(targetSettings, endpoints.from, endpoints.to);
		}
		weatherColorPublicationFailed = false;
	} catch (const std::exception& error) {
		endpoints = {};
		if (!weatherColorPublicationFailed)
			logger::warn("[AdaptiveBalance] Weather colour transition skipped: {}", error.what());
		weatherColorPublicationFailed = true;
	}
	std::scoped_lock lock(weatherColorMutex);
	weatherColorEndpoints = endpoints;
}

std::optional<std::array<RE::NiColor, 5>> AdaptiveBrightness::GetCorrectedWeatherColors(RE::Sky* sky, const SharedLightingSettings& lighting) const
{
	if (!sky || !sky->currentWeather || !sky->lastWeather || !(sky->currentWeatherPct > 0.0f && sky->currentWeatherPct < 1.0f) ||
		!IsRuntimeEnabled() || LocationContext::Get().inInterior ||
		sky->mode.get() != RE::Sky::Mode::kFull || sky->extLightingOverride || sky->currentRoom || sky->previousRoom ||
		!GetActiveWeatherProfile())
		return std::nullopt;
	WeatherColorEndpoints endpoints;
	{
		std::scoped_lock lock(weatherColorMutex);
		endpoints = weatherColorEndpoints;
	}
	if (endpoints.source != sky->lastWeather || endpoints.target != sky->currentWeather)
		return std::nullopt;
	const auto blended = GetWeatherColorGrades(lighting);
	if (endpoints.from == endpoints.to && std::ranges::all_of(blended, [](const auto& grade) { return grade.curve == 1.0f; }))
		return std::nullopt;
	const auto fromProfile = WeatherColorProfile(endpoints.from);
	const auto toProfile = WeatherColorProfile(endpoints.to);
	const auto from = GetWeatherColorGrades(GetEffectiveSharedLightingSettingsForWeather(&fromProfile));
	const auto to = GetWeatherColorGrades(GetEffectiveSharedLightingSettingsForWeather(&toProfile));
	if (std::equal(from.begin(), from.end(), to.begin(), WeatherColorGrading::CanBlendAfterGrading))
		return std::nullopt;
	RE::Sky::COLOR_BLEND timeBlend{};
	RE::TESWeather::ColorTime first = RE::TESWeather::ColorTime::kDay;
	RE::TESWeather::ColorTime second = first;
	static REL::Relocation<decltype(&RE::Sky::FillColorBlend)> fillColorBlend{ REL::VariantID(25706, 26253, 0x3C5B40) };
	const float pct = sky->currentWeatherPct;
	fillColorBlend(sky, timeBlend, sky->currentWeather, pct, first, second);
	if (first >= RE::TESWeather::ColorTime::kTotal || second >= RE::TESWeather::ColorTime::kTotal)
		return std::nullopt;
	const float weight = timeBlend.blend[0] + timeBlend.blend[2];
	if (!std::isfinite(weight) || weight < 0.0f || weight > 1.0f)
		return std::nullopt;
	std::array<RE::NiColor, 5> colors;
	bool changed = false;
	for (std::size_t i = 0; i < colors.size(); ++i) {
		colors[i] = sky->skyColor[weatherColorTypes[i]];
		if (WeatherColorGrading::CanBlendAfterGrading(from[i], to[i]))
			continue;
		const auto rawFrom = BlendWeatherColor(sky, endpoints.source, weatherColorTypes[i], first, second, weight);
		const auto rawTo = BlendWeatherColor(sky, endpoints.target, weatherColorTypes[i], first, second, weight);
		const auto sourceColor = WeatherColorGrading::Apply(rawFrom, from[i]);
		const auto targetColor = WeatherColorGrading::Apply(rawTo, to[i]);
		const auto reference = WeatherColorGrading::Apply(rawFrom * (1.0f - pct) + rawTo * pct, blended[i]);
		if (sourceColor && targetColor && reference) {
			colors[i] = WeatherColorGrading::Correct(colors[i], *reference, *sourceColor * (1.0f - pct) + *targetColor * pct);
			changed |= colors[i] != sky->skyColor[weatherColorTypes[i]];
		}
	}
	return changed ? std::optional{ colors } : std::nullopt;
}

struct AdaptiveBrightness::Hooks
{
	// Sky::Update computes sky colors before GetFog, so this hook can apply weather grading.
	struct Sky_GetFog
	{
		static void thunk(RE::Sky* a_sky)
		{
			globals::features::skySync.BeforeWeatherColors(a_sky);
			if (a_sky) {
				effect.Restore(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kEffectLighting]);
				statics.Restore(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyStatics]);
				upper.Restore(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyUpper]);
				middle.Restore(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyLower]);
				horizon.Restore(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kHorizon]);
			} else {
				effect = {};
				statics = {};
				upper = {};
				middle = {};
				horizon = {};
			}
			func(a_sky);
			globals::features::skySync.AfterWeatherColors(a_sky);
			if (!a_sky || !a_sky->currentWeather)
				return;

			try {
				const auto lighting = globals::features::adaptiveBrightness.GetEffectiveSharedLightingSettings();
				effect.Apply(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kEffectLighting], lighting.effectBrightness);
				statics.Apply(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyStatics], lighting.skyStaticBrightness);
				const auto& appearance = lighting.appearance;
				upper.ApplyGrade(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyUpper], appearance.skyTopIntensity, appearance.skyTopCurve,
					{ appearance.skyTopTint.x, appearance.skyTopTint.y, appearance.skyTopTint.z });
				middle.ApplyGrade(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyLower], appearance.skyMiddleIntensity, appearance.skyMiddleCurve,
					{ appearance.skyMiddleTint.x, appearance.skyMiddleTint.y, appearance.skyMiddleTint.z });
				horizon.ApplyGrade(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kHorizon], appearance.skyHorizonIntensity, appearance.skyHorizonCurve,
					{ appearance.skyHorizonTint.x, appearance.skyHorizonTint.y, appearance.skyHorizonTint.z });
				if (const auto colors = globals::features::adaptiveBrightness.GetCorrectedWeatherColors(a_sky, lighting)) {
					upper.Set(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyUpper], (*colors)[0]);
					middle.Set(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyLower], (*colors)[1]);
					horizon.Set(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kHorizon], (*colors)[2]);
					effect.Set(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kEffectLighting], (*colors)[3]);
					statics.Set(a_sky, a_sky->skyColor[RE::TESWeather::ColorTypes::kSkyStatics], (*colors)[4]);
				}
				loggedFailure = false;
			} catch (const std::exception& error) {
				if (!loggedFailure)
					logger::warn("[AdaptiveBalance] Weather color adjustment skipped: {}", error.what());
				loggedFailure = true;
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
		static inline WeatherColorAdjustment<RE::NiColor> effect;
		static inline WeatherColorAdjustment<RE::NiColor> statics;
		static inline WeatherColorAdjustment<RE::NiColor> upper;
		static inline WeatherColorAdjustment<RE::NiColor> middle;
		static inline WeatherColorAdjustment<RE::NiColor> horizon;
		static inline bool loggedFailure = false;
	};

	struct BSWaterShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
		{
			func(a_shader, a_pass, a_renderFlags);

			auto& adaptiveBalance = globals::features::adaptiveBrightness;
			if (!adaptiveBalance.NeedsVanillaPointLightData())
				return;

			const uint32_t lightCount =
				a_pass && a_pass->numLights > 0 ?
					a_pass->numLights - kFirstPointLightSceneIndex :
					0;
			adaptiveBalance.UpdateVanillaPointLightData(
				a_pass,
				lightCount,
				kWaterPointLightCBRegister);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	static void Install()
	{
		stl::write_vfunc<0x6, BSWaterShader_SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
		logger::info("[AdaptiveBalance] Installed shared-light water hook");
		AdaptiveBrightness::InstallWeatherColorHook();
	}
};

bool AdaptiveBrightness::InstallWeatherColorHook()
{
	static bool attempted = false;
	if (!attempted) {
		attempted = true;
		const auto error = stl::detour_thunk<Hooks::Sky_GetFog>(REL::RelocationID(25686, 26233));
		globals::features::adaptiveBrightness.weatherColorHookInstalled = error == NO_ERROR;
		if (error == NO_ERROR)
			logger::info("[AdaptiveBalance] Installed weather color hook");
		else
			logger::error("[AdaptiveBalance] Weather color hook failed ({}); weather brightness controls are unavailable", error);
	}
	return globals::features::adaptiveBrightness.weatherColorHookInstalled;
}

void AdaptiveBrightness::PostPostLoad()
{
	globals::features::grassOptimizations.GetRenderer().InstallHooks();
	Hooks::Install();
	AdaptiveBalanceDepthOfField::InstallHooks();
}

void AdaptiveBrightness::DataLoaded()
{
	UnderwaterDepthOfField::InstallHooks();
}
