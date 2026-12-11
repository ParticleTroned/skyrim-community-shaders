#include "FeatureBuffer.h"
#include "Features/Skin.h"

#include "Features/AdaptiveBrightness.h"
#include "Features/Bloom.h"
#include "Features/CloudShadows.h"
#include "Features/DynamicCubemaps.h"
#include "Features/ExtendedMaterials.h"
#include "Features/ExtendedTranslucency.h"
#include "Features/FoliageLighting.h"
#include "Features/GrassLighting.h"
#include "Features/HairSpecular.h"
#include "Features/IBL.h"
#include "Features/LODBlending.h"
#include "Features/LightLimitFix.h"
#include "Features/LinearLighting.h"
#include "Features/Skylighting.h"
#include "Features/SnowCover.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainVariation.h"
#include "Features/UnifiedWater.h"
#include "Features/WaterAppearance.h"
#include "Features/WetnessEffects.h"
#include "Features/Wetterness.h"
#include "Features/Wetterness/SnowMelt.h"
#include "TruePBR.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace
{
	using GrassLightingSettingsCB = GrassLighting::Settings;
	using ExtendedMaterialsSettingsCB = ExtendedMaterials::Settings;
	using DynamicCubemapsSettingsCB = DynamicCubemaps::CommonBufferData;
	using TerrainShadowsSettingsCB = TerrainShadows::PerFrame;
	using LightLimitFixSettingsCB = LightLimitFix::PerFrame;
	using WetnessEffectsSettingsCB = WetnessEffects::PerFrame;
	using WetternessSettingsCB = Wetterness::PerFrame;
	using SkylightingSettingsCB = Skylighting::SkylightingCB;
	using CloudShadowsSettingsCB = CloudShadows::Settings;
	using LODBlendingSettingsCB = LODBlending::Settings;
	using HairSpecularSettingsCB = HairSpecular::Settings;
	using TerrainVariationSettingsCB = TerrainVariation::Settings;
	using IBLSettingsCB = IBL::CommonBufferData;
	using ExtendedTranslucencySettingsCB = ExtendedTranslucency::PerFrame;
	using AdaptiveBalanceSettingsCB = AdaptiveBrightness::PerFrameData;
	using LinearLightingSettingsCB = LinearLighting::PerFrameData;
	using TerrainBlendingSettingsCB = TerrainBlending::Settings;
	using TruePBRSettingsCB = TruePBR::Settings;
	using FoliageLightingSettingsCB = FoliageLighting::Settings;
	using UnifiedWaterSettingsCB = UnifiedWater::CommonBufferData;
	using WaterAppearanceSettingsCB = WaterAppearance::Settings;
	using BloomSettingsCB = Bloom::Settings;
	using SnowCoverSettingsCB = SnowCover::PerFrame;

	// Keep these in lock-step with package/Shaders/Common/SharedData.hlsli::FeatureData.
	struct FeatureDataLayout
	{
		GrassLightingSettingsCB grassLightingSettings;
		ExtendedMaterialsSettingsCB extendedMaterialSettings;
		DynamicCubemapsSettingsCB cubemapCreatorSettings;
		TerrainShadowsSettingsCB terraOccSettings;
		LightLimitFixSettingsCB lightLimitFixSettings;
		WetnessEffectsSettingsCB wetnessEffectsSettings;
		WetternessSettingsCB wetternessSettings;
		SkylightingSettingsCB skylightingSettings;
		CloudShadowsSettingsCB cloudShadowsSettings;
		LODBlendingSettingsCB lodBlendingSettings;
		HairSpecularSettingsCB hairSpecularSettings;
		TerrainVariationSettingsCB terrainVariationSettings;
		IBLSettingsCB iblSettings;
		ExtendedTranslucencySettingsCB extendedTranslucencySettings;
		AdaptiveBalanceSettingsCB adaptiveBalanceSettings;
		LinearLightingSettingsCB linearLightingSettings;
		TerrainBlendingSettingsCB terrainBlendingSettings;
		TruePBRSettingsCB truePBRSettings;
		FoliageLightingSettingsCB foliageLightingSettings;
		UnifiedWaterSettingsCB unifiedWaterSettings;
		WaterAppearanceSettingsCB waterAppearanceSettings;
		BloomSettingsCB bloomSettings;
		Skin::SkinData skinData;
		SnowCoverSettingsCB snowCoverSettings;
		WetternessSnowMelt::ShaderData snowMeltSettings;
	};

	using FeatureDataTuple = std::tuple<
		GrassLightingSettingsCB,
		ExtendedMaterialsSettingsCB,
		DynamicCubemapsSettingsCB,
		TerrainShadowsSettingsCB,
		LightLimitFixSettingsCB,
		WetnessEffectsSettingsCB,
		WetternessSettingsCB,
		SkylightingSettingsCB,
		CloudShadowsSettingsCB,
		LODBlendingSettingsCB,
		HairSpecularSettingsCB,
		TerrainVariationSettingsCB,
		IBLSettingsCB,
		ExtendedTranslucencySettingsCB,
		AdaptiveBalanceSettingsCB,
		LinearLightingSettingsCB,
		TerrainBlendingSettingsCB,
		TruePBRSettingsCB,
		FoliageLightingSettingsCB,
		UnifiedWaterSettingsCB,
		WaterAppearanceSettingsCB,
		BloomSettingsCB,
		Skin::SkinData,
		SnowCoverSettingsCB,
		WetternessSnowMelt::ShaderData>;

	static_assert(sizeof(GrassLightingSettingsCB) == 64);
	static_assert(offsetof(GrassLightingSettingsCB, Enabled) == 28);
	static_assert(sizeof(ExtendedMaterialsSettingsCB) == 32);
	static_assert(offsetof(ExtendedMaterialsSettingsCB, ParallaxStrength) == 24);
	static_assert(offsetof(ExtendedMaterialsSettingsCB, EnableTerrainShadowFix) == 28);
	static_assert(sizeof(DynamicCubemapsSettingsCB) == 32);
	static_assert(offsetof(DynamicCubemapsSettingsCB, MaxMipLevel) == 4);
	static_assert(offsetof(DynamicCubemapsSettingsCB, CubemapColor) == 16);
	static_assert(sizeof(TerrainShadowsSettingsCB) == 48);
	static_assert(offsetof(TerrainShadowsSettingsCB, ZBlur) == 32);
	static_assert(offsetof(TerrainShadowsSettingsCB, pad0) == 36);
	static_assert(sizeof(LightLimitFixSettingsCB) == 32);
	static_assert(sizeof(WetnessEffectsSettingsCB) == 192);
	static_assert(sizeof(WetternessSettingsCB) == 272);
	static_assert(sizeof(SkylightingSettingsCB) == 256);
	static_assert(sizeof(CloudShadowsSettingsCB) == 16);
	static_assert(offsetof(CloudShadowsSettingsCB, Enabled) == 4);
	static_assert(sizeof(LODBlendingSettingsCB) == 32);
	static_assert(offsetof(LODBlendingSettingsCB, DisableTerrainVertexColors) == 12);
	static_assert(offsetof(LODBlendingSettingsCB, WaterReflectionStrength) == 28);
	static_assert(sizeof(HairSpecularSettingsCB) == 80);
	static_assert(sizeof(TerrainVariationSettingsCB) == 16);
	static_assert(sizeof(IBLSettingsCB) == 48);
	static_assert(sizeof(ExtendedTranslucencySettingsCB) == 16);
	static_assert(sizeof(AdaptiveBalanceSettingsCB) == 480);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, appearance) == 112);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, skySaturation) == 32);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, ambientMult) == 36);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, pointLightSaturation) == 80);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, fireIntensity) == 84);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, fireSaturation) == 88);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, fireCurve) == 92);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, pointLightCurve) == 96);
	static_assert(offsetof(AdaptiveBalanceSettingsCB, moonReflectionStrength) == 100);
	static_assert(sizeof(LinearLightingSettingsCB) == 112);
	static_assert(offsetof(LinearLightingSettingsCB, enableAdaptiveBrightnessColorAdjustments) == 100);
	static_assert(sizeof(TerrainBlendingSettingsCB) == 16);
	static_assert(sizeof(TruePBRSettingsCB) == 16);
	static_assert(offsetof(TruePBRSettingsCB, Enabled) == 4);
	static_assert(sizeof(FoliageLightingSettingsCB) == 32);
	static_assert(offsetof(FoliageLightingSettingsCB, EnableFoliageScattering) == 0);
	static_assert(offsetof(FoliageLightingSettingsCB, EnableFoliageAmbientBoost) == 4);
	static_assert(offsetof(FoliageLightingSettingsCB, EnableFoliageAmbientFlip) == 8);
	static_assert(offsetof(FoliageLightingSettingsCB, FoliageAmbientAmount) == 12);
	static_assert(offsetof(FoliageLightingSettingsCB, EnableGrassScattering) == 16);
	static_assert(sizeof(UnifiedWaterSettingsCB) == 48);
	static_assert(offsetof(UnifiedWaterSettingsCB, ShallowFallbackStrength) == 0);
	static_assert(offsetof(UnifiedWaterSettingsCB, DeepConnectionProbeReachUnits) == 4);
	static_assert(offsetof(UnifiedWaterSettingsCB, DeepContextDepthUnits) == 8);
	static_assert(offsetof(UnifiedWaterSettingsCB, ShoreContactMinFadePixels) == 12);
	static_assert(offsetof(UnifiedWaterSettingsCB, WaterTintColor) == 16);
	static_assert(offsetof(UnifiedWaterSettingsCB, WaterTintStrength) == 28);
	static_assert(offsetof(UnifiedWaterSettingsCB, ShoreDepthBlendRangeUnits) == 32);
	static_assert(offsetof(UnifiedWaterSettingsCB, ShallowSurfaceDepthRangeUnits) == 36);
	static_assert(offsetof(UnifiedWaterSettingsCB, ShallowFallbackMaxDistance) == 40);
	static_assert(offsetof(UnifiedWaterSettingsCB, DeepContextTransitionUnits) == 44);
	static_assert(sizeof(WaterAppearanceSettingsCB) == 64);
	static_assert(offsetof(WaterAppearanceSettingsCB, Enabled) == 0);
	static_assert(offsetof(WaterAppearanceSettingsCB, WaterBrightness) == 4);
	static_assert(offsetof(WaterAppearanceSettingsCB, GlobalReflectionAmount) == 8);
	static_assert(offsetof(WaterAppearanceSettingsCB, RefractionAmount) == 12);
	static_assert(offsetof(WaterAppearanceSettingsCB, SunSpecularMultiplier) == 16);
	static_assert(offsetof(WaterAppearanceSettingsCB, WaveAmplitude) == 20);
	static_assert(offsetof(WaterAppearanceSettingsCB, FresnelMin) == 24);
	static_assert(offsetof(WaterAppearanceSettingsCB, FresnelMax) == 28);
	static_assert(offsetof(WaterAppearanceSettingsCB, Muddiness) == 32);
	static_assert(offsetof(WaterAppearanceSettingsCB, CausticsStrength) == 36);
	static_assert(offsetof(WaterAppearanceSettingsCB, CausticsTiling) == 40);
	static_assert(offsetof(WaterAppearanceSettingsCB, CausticsSpeed) == 44);
	static_assert(offsetof(WaterAppearanceSettingsCB, CausticsDispersion) == 48);
	static_assert(offsetof(WaterAppearanceSettingsCB, ParallaxStrength) == 52);
	static_assert(offsetof(WaterAppearanceSettingsCB, ParallaxQuality) == 56);
	static_assert(sizeof(BloomSettingsCB) == 48);
	static_assert(offsetof(BloomSettingsCB, Enabled) == 0);
	static_assert(offsetof(BloomSettingsCB, BloomTint) == 20);
	static_assert(offsetof(BloomSettingsCB, CompressionThreshold) == 32);
	static_assert(offsetof(BloomSettingsCB, CompressionCeiling) == 36);
	static_assert(offsetof(BloomSettingsCB, BlendWeight) == 40);

	static_assert(std::is_standard_layout_v<FeatureDataLayout>);
	static_assert(std::is_trivially_copyable_v<FeatureDataLayout>);
	static_assert(sizeof(FeatureDataLayout) % 16 == 0);
	static_assert(offsetof(FeatureDataLayout, grassLightingSettings) == 0);
	static_assert(offsetof(FeatureDataLayout, extendedMaterialSettings) == sizeof(GrassLightingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, cubemapCreatorSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB));
	static_assert(offsetof(FeatureDataLayout, terraOccSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB));
	static_assert(offsetof(FeatureDataLayout, lightLimitFixSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB));
	static_assert(offsetof(FeatureDataLayout, wetnessEffectsSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB));
	static_assert(offsetof(FeatureDataLayout, wetternessSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB));
	static_assert(offsetof(FeatureDataLayout, skylightingSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB));
	static_assert(offsetof(FeatureDataLayout, cloudShadowsSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, lodBlendingSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB));
	static_assert(offsetof(FeatureDataLayout, hairSpecularSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB) + sizeof(LODBlendingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, terrainVariationSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB) + sizeof(LODBlendingSettingsCB) + sizeof(HairSpecularSettingsCB));
	static_assert(offsetof(FeatureDataLayout, iblSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB) + sizeof(LODBlendingSettingsCB) + sizeof(HairSpecularSettingsCB) + sizeof(TerrainVariationSettingsCB));
	static_assert(offsetof(FeatureDataLayout, extendedTranslucencySettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB) + sizeof(LODBlendingSettingsCB) + sizeof(HairSpecularSettingsCB) + sizeof(TerrainVariationSettingsCB) + sizeof(IBLSettingsCB));
	static_assert(offsetof(FeatureDataLayout, adaptiveBalanceSettings) == sizeof(GrassLightingSettingsCB) + sizeof(ExtendedMaterialsSettingsCB) + sizeof(DynamicCubemapsSettingsCB) + sizeof(TerrainShadowsSettingsCB) + sizeof(LightLimitFixSettingsCB) + sizeof(WetnessEffectsSettingsCB) + sizeof(WetternessSettingsCB) + sizeof(SkylightingSettingsCB) + sizeof(CloudShadowsSettingsCB) + sizeof(LODBlendingSettingsCB) + sizeof(HairSpecularSettingsCB) + sizeof(TerrainVariationSettingsCB) + sizeof(IBLSettingsCB) + sizeof(ExtendedTranslucencySettingsCB));
	static_assert(offsetof(FeatureDataLayout, linearLightingSettings) == offsetof(FeatureDataLayout, adaptiveBalanceSettings) + sizeof(AdaptiveBalanceSettingsCB));
	static_assert(offsetof(FeatureDataLayout, terrainBlendingSettings) == offsetof(FeatureDataLayout, linearLightingSettings) + sizeof(LinearLightingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, truePBRSettings) == offsetof(FeatureDataLayout, terrainBlendingSettings) + sizeof(TerrainBlendingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, foliageLightingSettings) == offsetof(FeatureDataLayout, truePBRSettings) + sizeof(TruePBRSettingsCB));
	static_assert(offsetof(FeatureDataLayout, unifiedWaterSettings) == offsetof(FeatureDataLayout, foliageLightingSettings) + sizeof(FoliageLightingSettingsCB));
	static_assert(offsetof(FeatureDataLayout, waterAppearanceSettings) == offsetof(FeatureDataLayout, unifiedWaterSettings) + sizeof(UnifiedWaterSettingsCB));
	static_assert(offsetof(FeatureDataLayout, bloomSettings) == offsetof(FeatureDataLayout, waterAppearanceSettings) + sizeof(WaterAppearanceSettingsCB));
	static_assert(offsetof(FeatureDataLayout, skinData) == offsetof(FeatureDataLayout, bloomSettings) + sizeof(BloomSettingsCB));
	static_assert(offsetof(FeatureDataLayout, snowCoverSettings) == offsetof(FeatureDataLayout, skinData) + sizeof(Skin::SkinData));
	static_assert(offsetof(FeatureDataLayout, snowMeltSettings) == offsetof(FeatureDataLayout, snowCoverSettings) + sizeof(SnowCoverSettingsCB));
	static_assert(sizeof(FeatureDataLayout) == offsetof(FeatureDataLayout, snowMeltSettings) + sizeof(WetternessSnowMelt::ShaderData));
	static_assert(sizeof(FeatureDataLayout) <= 65536);

	template <class T>
	void PackField(unsigned char* a_dst, size_t& a_offset, const T& a_value)
	{
		static_assert(std::is_standard_layout_v<T>);
		static_assert(std::is_trivially_copyable_v<T>);
		std::memcpy(a_dst + a_offset, std::addressof(a_value), sizeof(T));
		a_offset += sizeof(T);
	}

	template <class... Ts>
	std::pair<const unsigned char*, size_t> BuildFeatureBufferData(const Ts&... a_fields)
	{
		using PackedTuple = std::tuple<std::remove_cv_t<std::remove_reference_t<Ts>>...>;
		static_assert(std::is_same_v<PackedTuple, FeatureDataTuple>, "FeatureData packing order/type mismatch");

		constexpr size_t totalSize = (sizeof(Ts) + ...);
		static_assert(totalSize % 16 == 0);
		static_assert(totalSize == sizeof(FeatureDataLayout));

		alignas(16) static thread_local std::array<unsigned char, totalSize> data;
		// Initialize the complete payload, including inactive history samples.
		std::memset(data.data(), 0, data.size());

		size_t offset = 0;
		(PackField(data.data(), offset, a_fields), ...);

		return std::make_pair(data.data(), data.size());
	}
}

std::pair<const unsigned char*, size_t> GetFeatureBufferData(bool a_inWorld)
{
	auto grassLightingSettings = globals::features::grassLighting.settings;
	const auto snowCoverSettings = globals::features::snowCover.GetCommonBufferData(a_inWorld);
	const auto& snowMeltSettings = WetternessSnowMelt::GetCommonBufferData();
	const auto wetternessSettings = globals::features::wetterness.GetCommonBufferData();
	grassLightingSettings.Glossiness = globals::features::wetterness.GetEffectiveGrassGlossiness(
		grassLightingSettings.Glossiness,
		wetternessSettings);
	grassLightingSettings.SpecularStrength = globals::features::wetterness.GetEffectiveGrassSpecularStrength(
		grassLightingSettings.SpecularStrength,
		wetternessSettings);

	const auto balance = globals::features::adaptiveBrightness.GetCommonBufferData();
	const auto lighting = globals::features::linearLighting.GetCommonBufferData();
	globals::features::lightLimitFix.preparedColourState.PublishInputs(
		LightLimitFixDetail::PointLightColourInputs::FromSettings(balance, lighting));

	return BuildFeatureBufferData(
		grassLightingSettings,
		globals::features::extendedMaterials.settings,
		globals::features::dynamicCubemaps.GetCommonBufferData(),
		globals::features::terrainShadows.GetCommonBufferData(),
		globals::features::lightLimitFix.GetCommonBufferData(),
		globals::features::wetnessEffects.GetCommonBufferData(),
		wetternessSettings,
		globals::features::skylighting.GetCommonBufferData(a_inWorld),
		globals::features::cloudShadows.GetCommonBufferData(),
		globals::features::lodBlending.GetCommonBufferData(),
		globals::features::hairSpecular.settings,
		globals::features::terrainVariation.settings,
		globals::features::ibl.GetCommonBufferData(),
		globals::features::extendedTranslucency.GetCommonBufferData(),
		balance,
		lighting,
		globals::features::terrainBlending.settings,
		globals::features::truePBR.settings,
		globals::features::foliageLighting.GetCommonBufferData(),
		globals::features::unifiedWater.GetCommonBufferData(),
		globals::features::adaptiveBrightness.GetEffectiveWaterAppearanceSettings(),
		globals::features::adaptiveBrightness.GetEffectiveBloomSettings(),
		globals::features::skin.GetCommonBufferData(),
		snowCoverSettings,
		snowMeltSettings);
}
