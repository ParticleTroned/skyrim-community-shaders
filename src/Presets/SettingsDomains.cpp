#include "SettingsDomains.h"
#include "Features/GrassPlacementSettings.h"
#include "Features/SeasonalWeatherConfig.h"
#include "Features/SnowCover/Config.h"
#include "Features/UnifiedWaterSettingsMigration.h"
#include "LocationSkyLighting.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <map>
#include <set>
#include <stdexcept>

namespace Presets
{
	namespace
	{
		// Earlier VR snapshots always serialized this disabled option.
		constexpr auto kRetiredScreenSpaceKey = "EnableVanillaSSAO";

		// New serialized controls stay local until their ownership has been reviewed.
		const std::map<std::string_view, std::set<std::string_view>> profileKeys{
			{ "AdaptiveBrightness", { "enabled", "bloomEnabled", "useAmbientEffectLighting", "godrayFinalBrightness", "volumetricClarity", "godrays", "moonReflectionStrength", "dayStartHour", "nightStartHour", "transitionHours", "globalProfile", "depthOfField", "imageSpaceTint", "profiles", "locationOverrides" } },
			{ "SubsurfaceScattering", { "EnableSubsurfaceScattering", "EnableCharacterLighting", "CharacterLightingStrength", "SSMode", "BaseProfile", "HumanProfile", "BurleySamples", "MeanFreePathBase", "MeanFreePathHuman", "HumanMaleSSSIntensity", "HumanMaleSSSSaturation", "HumanMaleSSSBrightness", "HumanMaleSSSBaseSaturation", "HumanFemaleSSSIntensity", "HumanFemaleSSSSaturation", "HumanFemaleSSSBrightness", "HumanFemaleSSSBaseSaturation" } },
			{ "Skin", { "EnableSkin", "EnableSkinDetail", "UseSSS", "SkinMainRoughness", "SkinSecondRoughness", "SkinSpecularTexMultiplier", "SecondarySpecularStrength", "F0", "BaseColorMultiplier", "PhysicalMainRoughnessMultiplier", "PhysicalSecondRoughnessMultiplier", "PhysicalSpecularStrength", "ExtraEdgeRoughness", "FuzzStrength", "FuzzRoughness", "FuzzF0", "Translucency", "sssWidth", "SSSAmount", "SkinDetailStrength", "SkinDetailTiling", "BodyTilingMultiplier", "ExtraSkinWetness", "WetResponse", "WetFadeTime", "StartSweat", "FullSweat", "WetParams" } },
			{ "HairSpecular", { "Enabled", "HairGlossiness", "SpecularMult", "DiffuseMult", "EnableTangentShift", "PrimaryTangentShift", "SecondaryTangentShift", "HairSaturation", "SpecularIndirectMult", "DiffuseIndirectMult", "BaseColorMult", "Transmission", "EnableSelfShadow", "SelfShadowStrength", "SelfShadowExponent", "SelfShadowScale", "HairMode" } },
			{ "CloudShadows", { "Enabled", "Opacity" } },
			{ "FoliageLighting", { "EnableFoliageScattering", "EnableFoliageAmbientBoost", "EnableFoliageAmbientFlip", "FoliageAmbientAmount", "EnableGrassScattering" } },
			{ "GrassLighting", { "Glossiness", "SpecularStrength", "SubsurfaceScatteringAmount", "OverrideComplexGrassSettings", "BasicGrassBrightness", "EnableWrappedLighting", "ComplexGrassThreshold", "Enabled", "EnableNewLightingModel", "PBRWrappedLightingAmount", "SubsurfaceBalance", "CanopyOcclusion", "ClumpShading" } },
			{ "TruePBR", { "Enabled", "GrassEnabled", "VertexAOStrength" } },
			{ "TerrainTessellation", { "Enabled", "SharedBorders", "MaterialDisplacement", "FadeFraction", "Strength", "RiseLimit", "SurfaceNormals", "Curvature", "SmoothingRadius", "SmoothingAmount", "DecalMode" } },
			{ "SeasonalWeather", { "Enabled", "SkipGlobalControlledRegions", "MonthlyWeights", "ExcludedWorldspaces", "ExcludedRegions", "SnowAssignments", "WeatherCategories" } },
			{ "VR", { "EnableStereoBlend", "StereoBlendDepthSigma", "StereoBlendMaxFactor", "StereoBlendColorThreshold" } },
			{ "GrassCollision", { "EnableGrassCollision", "EnableAdvancedGrassCollision", "TrackRagdolls", "CollisionStrength", "CollisionRadiusScale", "GrassInteractionRadius", "CollisionImpactStrength", "SpringStrength", "Damping", "MaximumBend", "MaximumCompression", "CompressionHeight", "MaximumCompressibleGrassHeight", "CompressionRecovery" } },
			{ "LinearLighting", { "enableLinearLighting", "DisableInInteriors", "DisableInExteriors", "lightGamma", "colorGamma", "emitColorGamma", "glowmapGamma", "ambientGamma", "fogGamma", "fogAlphaGamma", "effectGamma", "effectAlphaGamma", "skyGamma", "waterGamma", "vlGamma", "ambientMult", "vanillaDiffuseColorMult", "emitColorMult", "glowmapMult", "effectLightingMult", "membraneEffectMult", "bloodEffectMult", "projectedEffectMult", "deferredEffectMult", "otherEffectMult" } },
			{ "ExtendedTranslucency", { "Enabled", "AlphaMode", "AlphaReduction", "AlphaSoftness", "AlphaStrength", "SkinnedOnly" } },
			{ "InteriorSun", { "Enabled", "ForceDoubleSidedRendering", "ForceSingleShadowCascade", "InteriorShadowDistance" } },
			{ "InverseSquareLighting", { "Enabled" } },
			{ "LODBlending", { "Enabled", "EnableWaterReflectionStrength", "LODTerrainBrightness", "LODObjectBrightness", "LODObjectSnowBrightness", "DisableTerrainVertexColors", "LODTerrainGamma", "LODObjectGamma", "LODObjectSnowGamma", "WaterReflectionStrength" } },
			{ "NeuralRendering", { "colour", "rendering" } },
			{ "Upscaling", { "sharpnessFSR", "sharpnessDLSS", "dlssSharpener", "motionAdaptiveRCAS", "motionSharpnessAdjustment", "motionSharpnessThreshold", "motionSharpnessCap" } },
			{ "SkySync", { "Enabled", "UseAlternateSunPath", "EnableSunLensFlare", "MoonLightSource", "SunPath", "CustomAngle", "SunriseBeginOffset", "SunriseEndOffset", "SunsetBeginOffset", "SunsetEndOffset", "MinShadowElevation", "DimSunlightUnderHorizon", "HorizonFadeHours" } },
			{ "ExtendedMaterials", { "EnableComplexMaterial", "EnableParallax", "EnableTerrain", "EnableHeightBlending", "EnableShadows", "EnableParallaxWarpingFix", "ParallaxStrength", "EnableTerrainShadowFix" } },
			{ "TerrainShadows", { "EnableTerrainShadow" } },
			{ "TerrainHelper", { "EnableTerrainHelper" } },
			{ "TerrainVariation", { "enableLODTerrainTilingFix", "enableMeshSupport" } },
			{ "VolumetricShadows", { "Enabled" } },
			{ "DynamicCubemaps", { "EnabledSSR", "EnabledCreator", "CubemapResolution" } },
			{ "TerrainBlending", { "Enabled", "TerrainCullDistance", "BlendStrength", "LandscapeSeams" } },
			{ "VolumetricLighting", { "ExteriorEnabled", "DisableWeatherInteractionDuringRain", "ExteriorQuality", "ExteriorCustomSize", "InteriorEnabled", "InteriorQuality", "InteriorCustomSize" } },
			{ "UnifiedWater", { kWaterSurfaceSettings.begin(), kWaterSurfaceSettings.end() } },
			{ "WaterHorizon", { "Enabled", "HazeDegrees" } },
			{ "FurShells", { "Enabled", "ShellCount", "Length", "BodyLength", "Droop", "RootThreshold", "TipThreshold", "RootDarkening", "ShellColor", "FadeStart", "FadeEnd", "HideCoveredFur", "OverlayFur", "MinFurPixels", "EnableWind", "WindStrength", "EnableWetFur", "WetStrength", "EnableTouch", "TouchStrength", "EnableDentRecovery", "FitHandCapsules", "PreciseContactSelection", "EnableHeldObjects", "ContactLimit", "ContactRange", "EnableInertia", "InertiaStrength", "InertiaPreset", "InertiaFrequency", "InertiaGain", "InertiaLengthExponent", "InertiaDroopExponent", "InertiaMaxBend", "ShowTouchEdges", "DistanceShellBudget" } },
			{ "WetnessEffects", { "EnableWetnessEffects", "MaxRainWetness", "MaxPuddleWetness", "MaxShoreWetness", "ShoreRange", "PuddleRadius", "PuddleMaxAngle", "PuddleMinWetness", "MinRainWetness", "SkinWetness", "WeatherTransitionSpeed", "EnableRaindropFx", "EnableSplashes", "EnableRipples", "EnableVanillaRipples", "RaindropFxRange", "RaindropGridSize", "RaindropInterval", "RaindropChance", "SplashesLifetime", "SplashesStrength", "SplashesMinRadius", "SplashesMaxRadius", "RippleStrength", "RippleRadius", "RippleBreadth", "RippleLifetime" } },
			{ "Wetterness", { "EnableWetterness", "MaxRainWetness", "MaxPuddleWetness", "MaxShoreWetness", "ShoreRange", "PuddleRadiusWorldUnits", "PuddleMaxAngle", "PuddleMinWetness", "MinRainWetness", "SkinWetness", "WeatherTransitionSpeed", "StoneDryingMultiplier", "DirtDryingMultiplier", "GrassDryingMultiplier", "EnableRaindropFx", "EnableSplashes", "EnableRipples", "EnableVanillaRipples", "EnableModernWetReflection", "EnableLegacyWetReflection", "RaindropFxRangeWorldUnits", "RaindropGridSize", "RaindropInterval", "RaindropChance", "SplashesLifetime", "SplashesStrength", "SplashesMinRadius", "SplashesMaxRadius", "RippleStrength", "RippleRadius", "RippleBreadth", "RippleLifetime", "PostRainPuddleWaterStrength", "RaindropTransitionFalloff", "WetDarkeningStrength", "WetHighlightReduction", "EnableForwardReflectionBias", "EnableVanillaReflectionCompensation", "WetFilmSpecularFloorScale", "RainContactWetnessScale", "ModernWetIndirectSpecularScale", "LegacyWetIndirectSpecularScale", "PuddleDryingHours", "PuddleLayout", "RainReflectionBalance", "PuddleSkyReflectionScale", "PostRainWaterClarity", "ShorePersistentDarkeningStrength", "WetnessDistanceFadeRange", "WetternessFadeRange", "RainGrassGlossiness", "RainGrassSpecularStrength", "RainGrassDarkening", "PuddleMaskMode", "RestrictPuddleSlopes", "PreserveWetnessHighlights", "EnableWeatherDrivenDryingModel" } },
			{ "SnowCover", { "Enable", "EnableExpensiveFoliage", "AffectHavok", "AffectFloraTint", "SnowHeightOffset", "RooftopSnow", "RooftopHeight", "RooftopExposure", "EnableGlints", "EnableRooftops", "EnableFoliageTint", "EnableBoundsCulling", "FireMeltEnabled", "FireMeltRadiusScale", "FireMeltStrength", "MeltWetnessEnabled", "SurvivalEnabled", "Global", "Regions" } },
			{ "ImageBasedLighting", { "EnableIBL", "PreserveFogLuminance", "UseStaticIBL", "DALCAmount", "EnvIBLScale", "SkyIBLScale", "EnvIBLSaturation", "SkyIBLSaturation", "FogAmount", "DALCMode", "DisableInInteriors", "DisableInWorldMap", "DisableInLoadingScreen", "CaptureWeatherBaselineOnSliderChange" } },
			{ "ScreenSpaceGI", { "Enabled", "EnableGI", "EnableExperimentalSpecularGI", "AOInteriorsOnly", "ILInteriorsOnly", "NumSlices", "NumSteps", "EnableAdaptiveSampling", "ResolutionMode", "ResourceProfile", "VRCullDistance", "EnableFoveated", "ExperimentalOCUEffectFoveation", "EnableStereoSync", "UseStereoReproject", "MinScreenRadius", "AORadius", "GIRadius", "Thickness", "DepthFadeRange", "GISaturation", "GIDistanceCompensation", "AOPower", "GIStrength", "EnableTemporalDenoiser", "EnableBlur", "DepthDisocclusion", "NormalDisocclusion", "MaxAccumFrames", "BlurRadius", "DistanceNormalisation" } },
			{ "ScreenSpaceShadows", { "Enable", "SampleCount", "VRBaseSamplesAtReference", "VRCullDistance", "EnableFoveated", "SurfaceThickness", "BilinearThreshold", "ShadowContrast" } },
			{ "Skylighting", { "MaxZenith", "MinDiffuseVisibility", "MinSpecularVisibility", "ProbeFieldSize", "ProbeGridQuality", "EnableSkylighting", "EnableIncrementalProbeUpdates", "EnableReceiverCulling", "StableSliceCount", "EnableReducedUpdateFrequency", "OcclusionUpdateInterval", "ProbeUpdateInterval", "IncludeMarkedRoofOccluders" } },
			{ "DetailMaps", { "Enabled", "Tiling", "AlbedoStrength", "NormalStrength", "RoughnessStrength", "FadeStart", "FadeEnd" } },
			{ "LightLimitFix", { "UseParticleLights087LegacyMode", "JsonPlacedLightsInteriorsOnly", "JsonPlacedLightsPortalStrictOnly", "EnableParticleLights", "ParticleLightsSaturation", "ParticleBrightness", "ParticleRadius", "BillboardBrightness", "BillboardRadius", "JsonPlacedLightIntensity", "EnableContactShadows", "ContactShadowsInteriorsOnly", "EnableParticleContactShadows" } },
			{ "Advanced", { "Refraction Scale", "PBR Metal Reflection Scale", "PBR Metal Highlight Scale" } },
		};

		bool OneOf(std::string_view value, std::initializer_list<std::string_view> choices)
		{
			return std::find(choices.begin(), choices.end(), value) != choices.end();
		}

		std::string_view Root(std::string_view path)
		{
			if (path.starts_with('/'))
				path.remove_prefix(1);
			return path.substr(0, path.find('/'));
		}

		Json SchemaShape(const Json& schema)
		{
			const auto type = schema.at("type").get<std::string>();
			if (type == "object") {
				Json result = Json::object();
				for (const auto& [key, value] : schema.at("properties").items()) result[key] = SchemaShape(value);
				return result;
			}
			if (type == "array") {
				Json result = Json::array();
				const auto item = SchemaShape(schema.at("items"));
				for (size_t i = 0; i < std::max(size_t{ 1 }, schema.value("minItems", size_t{ 1 })); ++i) result.push_back(item);
				return result;
			}
			if (type == "boolean")
				return false;
			if (type == "string")
				return "";
			if (type == "integer")
				return 0;
			if (type == "number")
				return 0.0;
			throw std::invalid_argument("Unsupported Visuals settings schema: " + type);
		}

		Json Select(std::string_view feature, const Json& value, SettingsDomain domain, const std::string& path)
		{
			if (value.is_object()) {
				Json result = Json::object();
				for (const auto& [key, item] : value.items()) {
					auto selected = Select(feature, item, domain, path + "/" + key);
					if (!selected.is_discarded())
						result[key] = std::move(selected);
				}
				if (!result.empty() || Classify(feature, path) == domain)
					return result;
			} else if (value.is_array()) {
				Json result = Json::array();
				bool selectedAny = value.empty() && Classify(feature, path) == domain;
				for (const auto& item : value) {
					auto selected = Select(feature, item, domain, path + "/*");
					selectedAny |= !selected.is_discarded();
					result.push_back(selected.is_discarded() ? Json::object() : std::move(selected));
				}
				if (selectedAny)
					return result;
			} else if (Classify(feature, path) == domain) {
				return value;
			}
			return Json(Json::value_t::discarded);
		}

		Json RestoreInherited(std::string_view feature, const Json& authored, const Json& previous,
			const Json& fallback, const std::string& path, bool retainLocal)
		{
			if (authored.is_object()) {
				Json result = authored;
				const auto& source = previous.is_object() ? previous : fallback;
				if (source.is_object()) {
					for (const auto& [key, value] : source.items()) {
						const auto child = path + "/" + key;
						if (!result.contains(key)) {
							// Older profiles omitted activation and display choices.
							if (feature == "AdaptiveBrightness" && OneOf(key, { "advanced", "bloomAdvanced", "waterAdvanced" }) && value.is_boolean()) {
								result[key] = value;
								continue;
							}
							if (retainLocal)
								for (auto domain : { SettingsDomain::Performance, SettingsDomain::Local }) {
									auto retained = Select(feature, value, domain, child);
									if (!retained.is_discarded())
										Overlay(result[key], retained);
								}
						}
					}
				}
				for (auto& [key, value] : result.items()) {
					const auto old = source.is_object() && source.contains(key) ? source.at(key) : Json{};
					const auto seed = fallback.is_object() && fallback.contains(key) ? fallback.at(key) : Json{};
					value = RestoreInherited(feature, value, old, seed, path + "/" + key, retainLocal);
				}
				return result;
			}
			if (authored.is_array()) {
				Json result = Json::array();
				std::map<std::string, const Json*> locations;
				if (path == "/locationOverrides" && previous.is_array())
					for (const auto& entry : previous)
						if (entry.is_object())
							locations.emplace(entry.value("key", ""), &entry);
				for (size_t i = 0; i < authored.size(); ++i) {
					Json old;
					if (path == "/locationOverrides" && previous.is_array()) {
						if (const auto found = locations.find(authored[i].value("key", "")); found != locations.end())
							old = *found->second;
					} else if (previous.is_array() && i < previous.size())
						old = previous[i];
					Json seed = fallback;
					if (fallback.is_array())
						seed = fallback.empty() ? Json{} : fallback[std::min(i, fallback.size() - 1)];
					result.push_back(RestoreInherited(feature, authored[i], old, seed, path + "/*", retainLocal));
				}
				return result;
			}
			if (retainLocal && Classify(feature, path) != SettingsDomain::Appearance && !previous.is_null())
				return previous;
			return authored;
		}

		Json Personal(std::string_view feature, const Json& value, const Json& baseline, const std::string& path)
		{
			if (IsCompleteSettingsMap(std::string_view(path).substr(path.rfind('/') + 1)))
				return value == baseline ? Json(Json::value_t::discarded) : value;
			if (value.is_object()) {
				Json result = Json::object();
				for (const auto& [key, child] : value.items()) {
					const auto old = baseline.is_object() && baseline.contains(key) ? baseline.at(key) : Json{};
					auto edit = Personal(feature, child, old, path + "/" + key);
					if (!edit.is_discarded())
						result[key] = std::move(edit);
				}
				if (!result.empty() || (value.empty() && Classify(feature, path) != SettingsDomain::Appearance))
					return result;
			} else {
				if (value.is_array()) {
					// Arrays are atomic in the upstream format; partial quality-only arrays would erase the art.
					for (auto domain : { SettingsDomain::Performance, SettingsDomain::Local })
						if (!Select(feature, value, domain, path).is_discarded())
							return value;
				} else if (Classify(feature, path) != SettingsDomain::Appearance)
					return value;
				if (!Difference(Json{ { "value", value } }, Json{ { "value", baseline } }).empty())
					return value;
			}
			return Json(Json::value_t::discarded);
		}
	}

	bool HasProfileSettings(std::string_view feature)
	{
		return profileKeys.contains(feature);
	}

	void MigrateVisualPatch(std::string_view feature, Json& values)
	{
		if (feature == "UnifiedWater")
			UnifiedWaterSettingsMigration::MigrateShallowSurface(values);
		else if (feature == "ScreenSpaceGI") {
			if (const auto field = values.find(kRetiredScreenSpaceKey); field != values.end() && *field == false)
				values.erase(field);
		}
	}

	bool SkipInteriorEdit(const Json& entry)
	{
		const auto feature = entry.find("feature");
		if (feature == entry.end())
			return false;
		return *feature == "NeuralRendering" ||
		       (*feature == "ScreenSpaceGI" && entry.contains("setting") && entry.at("setting") == kRetiredScreenSpaceKey &&
		        entry.contains("value") && entry.at("value") == false);
	}

	Json CompleteSettingsSchema(std::string_view feature, Json captured)
	{
		if (feature == "SeasonalWeather")
			return SchemaShape(SeasonalWeatherConfig::Schema());
		if (feature == "SnowCover") {
			const auto shape = SchemaShape(SnowConfig::Schemas().at("settings"));
			for (const auto* key : { "Global", "Regions" }) captured[key] = shape.at(key);
		}
		return captured;
	}

	bool IsDynamicSettingsMap(std::string_view path)
	{
		return path.starts_with("/AdaptiveBrightness/") && path.ends_with("/grassPlacement/modelOffsets");
	}

	bool IsCompleteSettingsMap(std::string_view key)
	{
		return key == "modelOffsets" || key == "Global";
	}

	bool HasVisualFeatureSwitch(std::string_view feature)
	{
		return OneOf(feature, { "AdaptiveBrightness", "CloudShadows", "DetailMaps", "ExtendedTranslucency", "FoliageLighting", "GrassCollision", "NeuralRendering", "TruePBR", "TerrainTessellation", "SeasonalWeather",
								  "FurShells", "GrassLighting", "HairSpecular", "ImageBasedLighting", "InteriorSun", "InverseSquareLighting",
								  "LinearLighting", "LODBlending", "ScreenSpaceGI", "ScreenSpaceShadows", "Skin", "Skylighting", "SkySync",
								  "SnowCover", "SubsurfaceScattering", "TerrainBlending", "TerrainHelper", "TerrainShadows", "VolumetricShadows", "WetnessEffects", "Wetterness" });
	}

	bool IsFeatureSwitchSetting(std::string_view key)
	{
		return OneOf(key, { "Enabled", "Enable", "enabled", "EnableSkin", "EnableGrassCollision",
							  "EnableWetterness", "EnableWetnessEffects", "EnableSkylighting", "EnableSubsurfaceScattering", "EnableTerrainHelper", "EnableTerrainShadow", "EnableIBL" });
	}

	SettingsDomain Classify(std::string_view feature, std::string_view path)
	{
		const auto key = Root(path);
		const auto found = profileKeys.find(feature);
		if (found == profileKeys.end() || !found->second.contains(key))
			return SettingsDomain::Local;
		if (feature == "WaterHorizon")
			return SettingsDomain::Appearance;
		if (IsFeatureSwitchSetting(key))
			return SettingsDomain::Performance;
		if (feature == "InteriorSun" && key == "ForceSingleShadowCascade")
			return SettingsDomain::Performance;
		if (feature == "AdaptiveBrightness") {
			if (path.ends_with("/ParallaxQuality"))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "Skin")
			return SettingsDomain::Appearance;
		if (feature == "SubsurfaceScattering")
			return key == "BurleySamples" ? SettingsDomain::Performance : SettingsDomain::Appearance;
		if (feature == "NeuralRendering") {
			if (key == "rendering") {
				auto field = path;
				if (field.starts_with('/'))
					field.remove_prefix(1);
				field = field.starts_with("rendering/") ? field.substr(std::string_view("rendering/").size()) : std::string_view{};
				return OneOf(field, { "neuralRenderingPreset", "neuralRenderingIntensity", "neuralRenderingLocalTone", "neuralRenderingLocalStructure", "neuralRenderingSkinStructure", "neuralRenderingStyle", "neuralRenderingNetwork",
										"neuralRenderingAutoMask", "neuralRenderingUICorrection", "neuralRenderingBlendFeather", "neuralRenderingCentralAreaPercent", "neuralRenderingCentralFeatherPixels", "neuralRenderingConfidenceRejectionPercent", "neuralRenderingFaceDetailProtectionPercent", "neuralCharacterSceneStrengthsEnabled", "neuralCharacterRenderingEnabled",
										"neuralCharacterFacesEnabled", "neuralCharacterSkinEnabled", "neuralCharacterHairEnabled", "neuralCharacterHumansEnabled", "neuralCharacterOtherHumanoidsEnabled",
										"neuralCharacterCreaturesEnabled", "neuralCharacterAnimalsEnabled", "neuralCharacterOtherActorsEnabled", "neuralCharacterProviderBlending", "neuralCharacterArmorEnabled", "neuralCharacterWeaponsEnabled",
										"neuralCharacterFaceStrength", "neuralCharacterSkinStrength", "neuralCharacterHairStrength", "neuralCharacterArmorStrength", "neuralCharacterWeaponsStrength",
										"neuralCharacterDepthAwareFeatherEnabled", "neuralCharacterFeatherRadius", "neuralCharacterDepthThreshold" }) ?
				           SettingsDomain::Appearance :
				           SettingsDomain::Local;
			}
			return SettingsDomain::Appearance;
		}
		if (feature == "Upscaling")
			return SettingsDomain::Appearance;
		if (feature == "GrassCollision")
			return SettingsDomain::Appearance;
		if (OneOf(feature, { "UnifiedWater", "TruePBR", "TerrainTessellation", "SeasonalWeather", "VR" }))
			return SettingsDomain::Appearance;
		if (OneOf(feature, { "HairSpecular", "CloudShadows", "FoliageLighting", "GrassLighting", "LinearLighting",
							   "ExtendedTranslucency", "InteriorSun", "InverseSquareLighting", "LODBlending", "SkySync",
							   "ExtendedMaterials", "TerrainShadows", "TerrainHelper", "TerrainVariation", "VolumetricShadows" }))
			return SettingsDomain::Appearance;
		if (feature == "DynamicCubemaps")
			return key == "CubemapResolution" ? SettingsDomain::Performance : SettingsDomain::Appearance;
		if (feature == "TerrainBlending")
			return key == "TerrainCullDistance" ? SettingsDomain::Performance : SettingsDomain::Appearance;
		if (feature == "DetailMaps")
			return key == "FadeStart" || key == "FadeEnd" ? SettingsDomain::Performance : SettingsDomain::Appearance;
		if (feature == "VolumetricLighting") {
			if (OneOf(key, { "ExteriorQuality", "InteriorQuality", "ExteriorCustomSize", "InteriorCustomSize" }))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "LightLimitFix") {
			if (OneOf(key, { "UseParticleLights087LegacyMode", "JsonPlacedLightsInteriorsOnly", "JsonPlacedLightsPortalStrictOnly", "EnableParticleLights", "ParticleLightsSaturation", "ParticleBrightness", "ParticleRadius", "BillboardBrightness", "BillboardRadius",
							   "JsonPlacedLightIntensity", "EnableContactShadows", "ContactShadowsInteriorsOnly", "EnableParticleContactShadows" }))
				return SettingsDomain::Appearance;
			return SettingsDomain::Local;
		}
		if (feature == "FurShells") {
			if (OneOf(key, { "ShellCount", "FadeStart", "FadeEnd", "MinFurPixels", "ContactLimit", "ContactRange", "DistanceShellBudget" }))
				return SettingsDomain::Performance;
			if (key == "ShowTouchEdges" || key == "Overrides")
				return SettingsDomain::Local;
			return SettingsDomain::Appearance;
		}
		if (OneOf(feature, { "Wetterness", "WetnessEffects" })) {
			if (key == "DebugSettings")
				return SettingsDomain::Local;
			if (OneOf(key, { "RaindropFxRange", "RaindropFxRangeWorldUnits", "WetternessFadeRange", "WetnessDistanceFadeRange", "RaindropGridSize", "RaindropInterval", "RaindropChance", "SplashesLifetime", "RippleLifetime" }))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "SnowCover") {
			if (key == "EnableBoundsCulling" || key == "EnableExpensiveFoliage")
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "ImageBasedLighting")
			return SettingsDomain::Appearance;
		if (feature == "ScreenSpaceGI") {
			if (OneOf(key, { "NumSlices", "NumSteps", "EnableAdaptiveSampling", "ResolutionMode", "ResourceProfile",
							   "VRCullDistance", "EnableFoveated", "ExperimentalOCUEffectFoveation", "EnableStereoSync", "UseStereoReproject",
							   "EnableTemporalDenoiser", "EnableBlur", "DepthDisocclusion", "NormalDisocclusion", "MaxAccumFrames", "BlurRadius" }))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "ScreenSpaceShadows") {
			if (OneOf(key, { "SampleCount", "VRBaseSamplesAtReference", "VRCullDistance", "EnableFoveated", "EnableStereoSync", "UseStereoReproject" }))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "Skylighting") {
			if (OneOf(key, { "ProbeGridQuality", "ProbeFieldSize", "IncludeMarkedRoofOccluders", "EnableIncrementalProbeUpdates", "EnableReceiverCulling", "StableSliceCount", "EnableReducedUpdateFrequency", "OcclusionUpdateInterval", "ProbeUpdateInterval" }))
				return SettingsDomain::Performance;
			return SettingsDomain::Appearance;
		}
		if (feature == "Advanced" && OneOf(key, { "Refraction Scale", "PBR Metal Reflection Scale", "PBR Metal Highlight Scale" }))
			return SettingsDomain::Appearance;
		return SettingsDomain::Local;
	}

	Json SelectDomain(std::string_view feature, const Json& settings, SettingsDomain domain)
	{
		auto result = Select(feature, settings, domain, "");
		return result.is_discarded() ? Json::object() : result;
	}

	void Overlay(Json& target, const Json& patch)
	{
		if (patch.is_object() && target.is_object()) {
			for (const auto& [key, value] : patch.items()) {
				if (IsCompleteSettingsMap(key))
					target[key] = value;
				else
					Overlay(target[key], value);
			}
		} else
			target = patch;
	}

	Json ReplaceAppearance(std::string_view feature, const Json& current, const Json& appearance)
	{
		Json fallback = current;
		if (feature == "AdaptiveBrightness" && current.contains("globalProfile"))
			fallback["locationOverrides"] = Json::array({ Json{ { "profile", current["globalProfile"] } } });
		return RestoreInherited(feature, appearance, current, fallback, "", true);
	}

	Json InheritLegacyVisualsFlags(std::string_view feature, const Json& current, const Json& patch)
	{
		return feature == "AdaptiveBrightness" ? RestoreInherited(feature, patch, current, Json{}, "", false) : patch;
	}

	Json PersonalSettings(std::string_view feature, const Json& current, const Json& baseline)
	{
		auto result = Personal(feature, current, baseline, "");
		return result.is_discarded() ? Json::object() : result;
	}

	Json Difference(const Json& current, const Json& baseline)
	{
		Json edits = Json::object();
		for (const auto& [key, value] : current.items()) {
			if (!baseline.contains(key)) {
				edits[key] = value;
				continue;
			}
			const auto& old = baseline.at(key);
			if (IsCompleteSettingsMap(key)) {
				if (value != old)
					edits[key] = value;
			} else if (value.is_object() && old.is_object()) {
				auto nested = Difference(value, old);
				if (!nested.empty())
					edits[key] = std::move(nested);
			} else if (value.is_number() && old.is_number()) {
				const auto number = old.get<double>();
				if (std::abs(value.get<double>() - number) > std::max(1e-6, std::abs(number) * 1e-5))
					edits[key] = value;
			} else if (value != old)
				edits[key] = value;
		}
		return edits;
	}

	void RemoveCovered(Json& edits, const Json& patch)
	{
		for (const auto& [key, value] : patch.items()) {
			if (!edits.contains(key))
				continue;
			if (!IsCompleteSettingsMap(key) && value.is_object() && edits[key].is_object()) {
				RemoveCovered(edits[key], value);
				if (edits[key].empty())
					edits.erase(key);
			} else
				edits.erase(key);
		}
	}

	bool ValidatePatch(const Json& patch, const Json& schema, std::string& error, const std::string& path, ValidationMode mode)
	{
		if (IsDynamicSettingsMap(path))
			return GrassPlacement::Validate(Json{ { "modelOffsets", patch } }, error);
		try {
			if (path == "/SeasonalWeather" || (path.starts_with("/SeasonalWeather/") && std::count(path.begin(), path.end(), '/') == 2)) {
				(void)SeasonalWeatherConfig::Parse(path == "/SeasonalWeather" ? patch : Json{ { path.substr(path.rfind('/') + 1), patch } });
				return true;
			}
			if (path == "/SnowCover/Global" || path == "/SnowCover/Regions") {
				(void)SnowConfig::Overrides::Load(Json{ { path.substr(path.rfind('/') + 1), patch } });
				return true;
			}
		} catch (const std::exception& failure) {
			error = failure.what();
			return false;
		}
		if (path.starts_with("/AdaptiveBrightness/locationOverrides/") && path.ends_with("/skyLighting") &&
			!LocationSkyLighting::Validate(patch, error))
			return false;
		if (std::count(path.begin(), path.end(), '/') > MaxSettingsDepth) {
			error = "Settings are nested too deeply";
			return false;
		}
		if (patch.is_object() && schema.is_object()) {
			for (const auto& [key, value] : patch.items()) {
				if (!schema.contains(key)) {
					if (mode == ValidationMode::SettingsSnapshot)
						continue;
					error = "Unrecognized setting: " + path + "/" + key;
					return false;
				}
				if (!ValidatePatch(value, schema.at(key), error, path + "/" + key, mode))
					return false;
			}
			return true;
		}
		if (patch.is_array() && schema.is_array()) {
			if (patch.size() > 4096) {
				error = "Too many entries: " + path;
				return false;
			}
			if (mode == ValidationMode::ClosedPatch && !path.ends_with("/locationOverrides") && patch.size() != schema.size()) {
				error = "Incorrect array length: " + path;
				return false;
			}
			std::set<std::string> locations;
			for (size_t i = 0; i < patch.size(); ++i) {
				if (schema.empty()) {
					if (mode == ValidationMode::SettingsSnapshot)
						continue;
					error = "No entry schema available: " + path;
					return false;
				}
				if (path.ends_with("/locationOverrides")) {
					const auto& entry = patch[i];
					if (!entry.is_object() || !entry.contains("key") || !entry["key"].is_string() ||
						entry["key"].get_ref<const std::string&>().empty() || !locations.insert(entry["key"].get<std::string>()).second) {
						error = "Missing or duplicate location key: " + path;
						return false;
					}
				}
				if (!ValidatePatch(patch[i], schema[std::min(i, schema.size() - 1)], error, path + "/" + std::to_string(i), mode))
					return false;
			}
			return true;
		}
		const bool number = patch.is_number() && schema.is_number();
		if (number && (path == "/SubsurfaceScattering/SSMode" || path == "/HairSpecular/HairMode") &&
			(patch.get<double>() < 0.0 || patch.get<double>() > 1.0)) {
			error = "Unsupported rendering mode: " + path;
			return false;
		}
		if (number && (path == "/WetnessEffects/RaindropGridSize" || path == "/WetnessEffects/RaindropInterval" || path == "/WetnessEffects/RippleLifetime") && patch.get<double>() <= 0.0) {
			error = "Expected a positive value: " + path;
			return false;
		}
		if ((number && (!std::isfinite(patch.get<double>()) || std::abs(patch.get<double>()) > 1e9)) ||
			(schema.is_number_unsigned() && number && patch.get<double>() < 0.0) ||
			(!number && patch.type() != schema.type()) || patch.is_null() ||
			(schema.is_number_integer() && !patch.is_number_integer()) ||
			(patch.is_string() && patch.get_ref<const std::string&>().size() > 4096)) {
			error = "Invalid setting type or value: " + path;
			return false;
		}
		return true;
	}
}
