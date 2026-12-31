#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace SettingsMigrations
{
	/** A migration rejected before mutation must retain the current feature settings. */
	struct Rejected : std::invalid_argument
	{
		using std::invalid_argument::invalid_argument;
	};

	inline constexpr std::string_view kEditorSettingsName = "CSX Editor";
	inline constexpr std::string_view kLegacyEditorSettingsName = "CS Editor";

	/** Normalize an editor settings layer before merging; explicit current values take precedence. */
	inline bool MigrateEditorSettingsRootLayer(nlohmann::json& settings)
	{
		if (!settings.is_object())
			return false;
		const auto legacy = settings.find(kLegacyEditorSettingsName);
		if (legacy == settings.end())
			return false;
		if (!settings.contains(kEditorSettingsName))
			settings[std::string(kEditorSettingsName)] = std::move(*legacy);
		settings.erase(std::string(kLegacyEditorSettingsName));
		return true;
	}

	/** A missing boot section inherits defaults and needs no repair. */
	inline bool HasMalformedBootSettings(const nlohmann::json& settings)
	{
		const auto boot = settings.find("Disable at Boot");
		return boot != settings.end() && !boot->is_object();
	}

	/** An empty overlay preserves inherited switches in both legacy and managed profiles. */
	inline void NormalizeBootSettings(nlohmann::json& settings)
	{
		if (HasMalformedBootSettings(settings))
			settings["Disable at Boot"] = nlohmann::json::object();
	}

	/** Preserve a legacy Reverse Z startup disable as its single depth-mode setting. */
	inline void MigrateReverseZStartup(nlohmann::json& settings)
	{
		auto disabled = settings.find("Disable at Boot");
		if (disabled == settings.end() || !disabled->is_object())
			return;
		auto entry = disabled->find("ReverseZ");
		if (entry == disabled->end() || !entry->is_boolean())
			return;
		if (entry->get<bool>()) {
			auto& reverseZ = settings["Reverse Z"];
			if (!reverseZ.is_object())
				reverseZ = nlohmann::json::object();
			reverseZ["EnableReverseZBuffer"] = false;
		}
		disabled->erase("ReverseZ");
	}

	/** Utility numeric fields must remain finite when converted to renderer floats. */
	inline bool IsFiniteUtilityNumber(const nlohmann::json& a_value)
	{
		return a_value.is_number() && std::isfinite(a_value.get<double>()) &&
		       std::abs(a_value.get<double>()) <= std::numeric_limits<float>::max();
	}
	/** Reject fractional, negative and overflowing values before unsigned conversion. */
	inline bool IsUtilityUnsignedInteger(const nlohmann::json& a_value)
	{
		return a_value.is_number_integer() && a_value.get<double>() >= 0 &&
		       a_value.get<double>() <= std::numeric_limits<uint32_t>::max();
	}

	/** Resolve older Wetterness fields before an inherited current key can mask a personal choice. */
	inline void MigrateWetternessSettings(nlohmann::json& settings)
	{
		if (!settings.is_object())
			return;
		const auto migrateToggle = [&](const char* alias, const char* current) {
			const auto legacy = settings.find(alias);
			if (legacy == settings.end())
				return;
			if (!settings.contains(current) && (legacy->is_boolean() || IsFiniteUtilityNumber(*legacy))) {
				const bool enabled = legacy->is_boolean() ? legacy->get<bool>() : legacy->get<double>() != 0.0;
				settings[current] = enabled ? 1u : 0u;
			}
			settings.erase(legacy);
		};
		migrateToggle("EnableWetnessEffects", "EnableWetterness");
		// The original switch selects Simple (0) or Textured (1).
		migrateToggle("EnableProceduralPuddleNoise", "PuddleMaskMode");
		for (const auto* alias : { "WetnessFadeRange", "WetnessDistanceFadeRange" }) {
			if (const auto legacy = settings.find(alias); legacy != settings.end()) {
				if (!settings.contains("WetternessFadeRange") && IsFiniteUtilityNumber(*legacy))
					settings["WetternessFadeRange"] = *legacy;
				settings.erase(legacy);
			}
		}
	}

	/** Only aliases inside Wetterness belong to it. Standalone packages keep separate settings. */
	inline void MigrateWetternessRootLayer(nlohmann::json& layer)
	{
		if (auto settings = layer.find("Wetterness"); settings != layer.end())
			MigrateWetternessSettings(*settings);
	}

	inline constexpr std::string_view kAdaptiveBalanceSettingsName = "Visuals";
	inline constexpr std::string_view kLegacyAdaptiveBalanceSettingsName = "Adaptive Balance";
	inline constexpr std::string_view kLegacyAdaptiveBrightnessSettingsName = "Adaptive Brightness";
	inline constexpr std::array kLegacyAppearanceSettingsNames{ kLegacyAdaptiveBalanceSettingsName, kLegacyAdaptiveBrightnessSettingsName,
		std::string_view{ "AdaptiveBalance" }, std::string_view{ "AdaptiveBrightness" } };
	inline constexpr std::string_view kAdaptiveBalanceFeatureName = "AdaptiveBrightness";
	inline constexpr std::string_view kCSUtilitySettingsName = "CS Utility";
	inline constexpr std::string_view kCSUtilityFeatureName = "CSUtility";
	inline constexpr std::string_view kOSUtilitySettingsName = "OS Utility";
	inline constexpr std::string_view kOSUtilityFeatureName = "OSUtility";
	inline constexpr std::string_view kDepthOfFieldSettingsKey = "depthOfField";
	inline constexpr std::array<std::string_view, 2> kLegacyUtilityFeatureNames{
		kOSUtilityFeatureName, kCSUtilityFeatureName
	};
	/** Supported utility settings as legacy and Adaptive Balance JSON pointers. */
	inline constexpr std::array<std::pair<std::string_view, std::string_view>, 43> kLegacyUtilityAppearanceFields{ {
		{ "/useAmbientEffectLighting", "/useAmbientEffectLighting" },
		{ "/skyBrightness", "/globalProfile/skyBrightnessMult" },
		{ "/cloudBrightness", "/globalProfile/cloudBrightnessMult" },
		{ "/skySaturation", "/globalProfile/skySaturation" },
		{ "/cloudSaturation", "/globalProfile/cloudSaturation" },
		{ "/ambientLightMult", "/globalProfile/ambientMult" },
		{ "/directionalLightMult", "/globalProfile/directionalLightMult" },
		{ "/pointLightMult", "/globalProfile/pointLightMult" },
		{ "/linearPointLightMult", "/globalProfile/linearPointLightMult" },
		{ "/spotlightMult", "/globalProfile/spotlightMult" },
		{ "/linearSpotlightMult", "/globalProfile/linearSpotlightMult" },
		{ "/omnidirectionalBulbMult", "/globalProfile/omnidirectionalBulbMult" },
		{ "/linearOmnidirectionalBulbMult", "/globalProfile/linearOmnidirectionalBulbMult" },
		{ "/sceneBrightness", "/globalProfile/brightness" },
		{ "/emitColorMult", "/globalProfile/emitColorMult" },
		{ "/glowmapMult", "/globalProfile/glowmapMult" },
		{ "/effectLightingMult", "/globalProfile/effectLightingMult" },
		{ "/skyGammaOffset", "/globalProfile/skyGammaOffset" },
		{ "/cloudGammaOffset", "/globalProfile/cloudGammaOffset" },
		{ "/effectBrightness", "/globalProfile/effectBrightness" },
		{ "/skyStaticBrightness", "/globalProfile/skyStaticBrightness" },
		{ "/skyStaticTransparency", "/globalProfile/skyStaticTransparency" },
		{ "/fogGammaOffset", "/globalProfile/fogGammaOffset" },
		{ "/fogAlphaGammaOffset", "/globalProfile/fogAlphaGammaOffset" },
		{ "/fogIntensity", "/globalProfile/fogIntensity" },
		{ "/waterGammaOffset", "/globalProfile/waterGammaOffset" },
		{ "/vlGammaOffset", "/globalProfile/vlGammaOffset" },
		{ "/vlIntensity", "/godrayFinalBrightness" },
		{ "/sunGlareIntensity", "/globalProfile/sunGlareIntensity" },
		{ "/water/brightness", "/globalProfile/water/WaterBrightness" },
		{ "/water/reflectionAmount", "/globalProfile/water/GlobalReflectionAmount" },
		{ "/water/refractionAmount", "/globalProfile/water/RefractionAmount" },
		{ "/water/sunSpecularMultiplier", "/globalProfile/water/SunSpecularMultiplier" },
		{ "/water/waveAmplitude", "/globalProfile/water/WaveAmplitude" },
		{ "/water/fresnelMin", "/globalProfile/water/FresnelMin" },
		{ "/water/fresnelMax", "/globalProfile/water/FresnelMax" },
		{ "/water/muddiness", "/globalProfile/water/Muddiness" },
		{ "/water/causticsStrength", "/globalProfile/water/CausticsStrength" },
		{ "/water/causticsTiling", "/globalProfile/water/CausticsTiling" },
		{ "/water/causticsSpeed", "/globalProfile/water/CausticsSpeed" },
		{ "/water/causticsDispersion", "/globalProfile/water/CausticsDispersion" },
		{ "/water/parallaxStrength", "/globalProfile/water/ParallaxStrength" },
		{ "/water/parallaxQuality", "/globalProfile/water/ParallaxQuality" },
	} };

	inline constexpr std::string_view kUnifiedWaterSettingsName = "Unified Water";
	inline constexpr std::string_view kUnifiedWaterFeatureName = "UnifiedWater";
	inline constexpr std::string_view kVolumetricLightingSettingsName = "Volumetric Lighting";
	inline constexpr std::string_view kVolumetricLightingFeatureName = "VolumetricLighting";
	inline constexpr std::string_view kLegacyWaterAppearanceSettingsKey = "waterAppearance";
	inline constexpr std::string_view kLegacyWaterAppearanceForceGlobalKey = "forceGlobal";
	inline constexpr std::string_view kLegacyWaterProfileExplicitKey = "legacyWaterExplicit";
	inline constexpr std::array<std::string_view, 8> kLegacyUnifiedWaterAppearanceKeys{
		"WaterBrightness",
		"GlobalReflectionAmount",
		"RefractionAmount",
		"SunSpecularMultiplier",
		"WaveAmplitude",
		"FresnelMin",
		"FresnelMax",
		"Muddiness"
	};

	inline constexpr std::array<std::string_view, 8> kLegacyCSUtilityLightingKeys{
		"skyBrightness",
		"directionalLightMult",
		"pointLightMult",
		"linearPointLightMult",
		"spotlightMult",
		"linearSpotlightMult",
		"omnidirectionalBulbMult",
		"linearOmnidirectionalBulbMult"
	};

	// Checks whether a JSON value has the same deserializable shape as a default
	// value. Number types are intentionally interchangeable because the settings
	// serializers accept both integral and floating-point representations.
	bool MatchesJsonSchema(const nlohmann::json& a_value, const nlohmann::json& a_schema);

	// Checks whether an object carries at least one of Unified Water's eight
	// former appearance-control values.
	bool HasLegacyUnifiedWaterAppearanceValues(const nlohmann::json& a_value);

	/** Seed absent cloud controls from a profile's formerly shared sky values. */
	bool MigrateCloudProfileSettings(nlohmann::json& a_profile);

	/** Migrate cloud controls within one Adaptive Balance source before merging. */
	bool MigrateCloudSettingsLayer(nlohmann::json& a_settings);

	// Migrates one root-settings source layer in place. Adaptive Balance and Adaptive
	// Brightness roots are folded into Visuals, with explicit values under the new name
	// taking precedence. Legacy CS Utility renderer fields and Unified Water's former
	// global appearance fields are then moved into the canonical root. The CS Utility
	// enabled value moves into depthOfField and gates migrated global lighting when
	// renderer values are present. OS Utility is an alias; inactive Bloom data remains.
	bool MigrateAdaptiveBalanceRootLayer(
		nlohmann::json& a_layer,
		bool a_forceLegacyWaterAppearance = false);
	/** Converts a user source atomically; rejected values retain the entire original layer. */
	bool PrepareUserSettingsLayer(nlohmann::json& a_layer, std::string& a_error);

	// Marks explicit profile water values in one source layer before it is merged.
	// The marker is consumed during Adaptive Balance's legacy migration and is not
	// emitted by its normal settings serialization.
	bool MarkExplicitAdaptiveBalanceWaterProfiles(nlohmann::json& a_adaptiveBalanceLayer);

	// Reports whether this source layer carries a legacy Unified Water global
	// appearance patch that must supersede lower-priority profile values.
	bool HasForcedLegacyWaterAppearance(const nlohmann::json& a_adaptiveBalanceLayer);

	// Removes source markers from a lower-priority merged layer before a legacy
	// Unified Water global patch is applied over it.
	void ClearExplicitAdaptiveBalanceWaterProfiles(nlohmann::json& a_adaptiveBalanceLayer);

	// Routes one feature-scoped CSUtility or OSUtility source layer. Recognized
	// settings become an AdaptiveBrightness patch; data without a complete canonical
	// representation, including inactive Bloom presets, remains in the source.
	nlohmann::json ExtractAdaptiveBalanceFeaturePatch(nlohmann::json& a_csUtilityLayer);
	/** Retires consumed user fields, retaining unsupported data without replaying Bloom. */
	void RetireAdaptiveBalanceFeaturePatch(nlohmann::json& a_legacyLayer);

	// Splits the eight legacy appearance controls from a feature-scoped UnifiedWater
	// source layer. The moved fields are removed from a_unifiedWaterLayer and returned
	// as an AdaptiveBrightness feature patch; all structural water settings remain.
	nlohmann::json ExtractAdaptiveBalanceWaterFeaturePatch(nlohmann::json& a_unifiedWaterLayer);

	/** Move legacy godray appearance leaves into Adaptive Balance, retaining renderer settings. */
	nlohmann::json ExtractAdaptiveBalanceGodrayFeaturePatch(nlohmann::json& a_volumetricLayer);
}
