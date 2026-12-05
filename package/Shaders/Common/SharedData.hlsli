#ifndef __SHARED_DATA_DEPENDENCY_HLSL__
#define __SHARED_DATA_DEPENDENCY_HLSL__

#include "Common/ReverseZ.hlsli"

#include "Common/FrameBuffer.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"
#include "Common/VR.hlsli"

namespace SharedData
{

#if defined(PSHADER) || defined(CSHADER) || defined(COMPUTESHADER)
	cbuffer SharedData : register(b5)
	{
		float4 WaterData[25];
		float4 DirLightDirection;
		float4 DirLightColor;
		float4 CameraData;
		float4 BufferDim;
		float Timer;
		uint FrameCount;
		uint FrameCountAlwaysActive;
		bool InInterior;                // If the area lacks a directional shadow light e.g. the sun or moon
		bool InMapMenu;                 // If the world/local map is open (note that the renderer is still deferred here)
		bool HideSky;                   // HideSky flag in WorldSpace, e.g. Blackreach
		float MipBias;                  // Offset to mip level for TAA sharpness
		float WaterSystemHeight;        // TES::GetWaterHeight at eye-0 in camera-relative Z; -FLT_MAX when no water body found (VR only)
		float RefractionScale;          // Global scale for ImageSpace refraction heat warp (1.0 = base CSX)
		float PBRMetalReflectionScale;  // Global scale for PBR metal reflections (1.0 = default)
		float PBRMetalHighlightScale;   // Global scale for direct PBR metal highlights (1.0 = default)
		uint HasDirectionalShadows;     // Exterior or Interior Sun directional shadow availability
		float VolumetricLightingSaturation;
		float VolumetricLightingReserved;
		float SSSHumanMaleIntensity;
		float SSSHumanMaleSaturation;
		float SSSHumanMaleBrightness;
		float SSSHumanMaleBaseSaturation;
		float SSSHumanFemaleIntensity;
		float SSSHumanFemaleSaturation;
		float SSSHumanFemaleBrightness;
		float SSSHumanFemaleBaseSaturation;
		uint VolumetricShadowsEnabled;
		float VolumetricLightingOpacity;
		float4 AmbientSHR;
		float4 AmbientSHG;
		float4 AmbientSHB;
		float4 VRFoveationData0;          // x=center scale, y=feather, z=horizontal scale, w=lighting auxiliary mode: 0 off, 1 feathered, 2 hard cutoff
		float4 VRFoveationModes;          // x=SSR raymarch mode, y=water parallax mode, z=Wetterness dynamic detail mode, w=unused: 0 off, 1 feathered, 2 hard cutoff
		float4 VRFoveationCenterOffsets;  // xy=left eye offset, zw=right eye offset

		float4 VolumetricLightingCustomColor;  // rgb=custom color, w=contribution
		float4 VolumetricLightingClarity;      // x=haze suppression, y=shaft intensity, zw=reserved
	};

	struct GrassLightingSettings
	{
		float Glossiness;
		float SpecularStrength;
		float SubsurfaceScatteringAmount;
		bool OverrideComplexGrassSettings;

		float BasicGrassBrightness;
		bool EnableWrappedLighting;
		float ComplexGrassThreshold;
		uint Enabled;
		uint EnableNewLightingModel;
		float PBRWrappedLightingAmount;
		float SubsurfaceBalance;
		float CanopyOcclusion;
		float ClumpShading;
		uint3 padding;
	};

	struct CPMSettings
	{
		bool EnableComplexMaterial;
		bool EnableParallax;
		bool EnableTerrainParallax;
		bool EnableHeightBlending;
		bool EnableShadows;
		bool EnableParallaxWarpingFix;
		float ParallaxStrength;
		uint pad0;
	};

	struct CubemapCreatorSettings
	{
		uint Enabled;
		float MaxMipLevel;
		float2 pad0;

		float4 CubemapColor;
	};

	struct TerraOccSettings
	{
		bool EnableTerrainShadow;
		float3 Scale;
		float2 ZRange;
		float2 Offset;
		float ZBlur;
		float3 pad0;
	};

	struct LightLimitFixSettings
	{
		uint EnableLightsVisualisation;
		uint LightsVisualisationMode;
		uint ContactShadowFlags;
		uint ContactShadowParams;
		uint3 ClusterSize;
		uint ClusteredLightFlags;
	};

	struct WetnessEffectsSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		bool EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float WeatherTransitionSpeed;
		bool EnableRaindropFx;

		bool EnableSplashes;
		bool EnableRipples;
		uint EnableVanillaRipples;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float pad0;
	};

	struct WetternessSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		uint EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float PuddleLayout;
		float StoneDryingMultiplier;
		float DirtDryingMultiplier;
		float GrassDryingMultiplier;
		uint EnableRaindropFx;

		uint EnableSplashes;
		uint EnableRipples;
		uint EnableModernWetReflection;
		uint EnableLegacyWetReflection;
		float WetIndirectSpecularScale;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float PostRainPuddleWaterStrength;

		float RaindropTransitionFalloff;
		float WetDarkeningStrength;
		float WetHighlightReduction;
		uint EnableForwardReflectionBias;
		uint EnableVanillaReflectionCompensation;
		float WetFilmSpecularFloorScale;
		float ShorePersistentDarkeningStrength;
		uint PackedPostRainControl;
		uint PackedRainReflectionControl;
		// View-depth fade/cull range for dev-style wetness distance fading, in game units.
		uint WetnessDistanceFadeRangePacked;
		float RainContactWetnessScale;

		float GrassWetnessPhase;
		float NightFactor;
		float GrassWetDarkeningStrength;
		uint PuddleMaskMode;
	};

	struct SkylightingSettings
	{
		row_major float4x4 OcclusionViewProj;
		float4 OcclusionSHBasis4Pi;

		float3 PosOffset;  // cell origin in camera model space
		uint PosOffsetPadding;
		uint3 ArrayOrigin;  // xyz: array origin
		uint Enabled;
		int4 ValidMargin;
		uint3 ArrayDims;
		float ProbeFieldSize;

		float MinDiffuseVisibility;
		float MinSpecularVisibility;
		uint ProbeUpdateSliceStart;
		uint ProbeUpdateSliceCount;
		uint ShadowDataAvailable;
		uint AccumulateOcclusion;
		uint2 ShadowDataPadding;
		row_major float4x4 ZenithViewProj;
		float3 ZenithOffset;
		uint ZenithValid;
	};

	struct CloudShadowsSettings
	{
		float Opacity;
		uint Enabled;
		float2 pad0;
	};

	struct LODBlendingSettings
	{
		float LODTerrainBrightness;
		float LODObjectBrightness;
		float LODObjectSnowBrightness;
		uint Flags;
		float LODTerrainGamma;
		float LODObjectGamma;
		float LODObjectSnowGamma;
		float WaterReflectionStrength;
	};

	struct HairSpecularSettings
	{
		uint Enabled;
		float HairGlossiness;
		float SpecularMult;
		float DiffuseMult;
		uint EnableTangentShift;
		float PrimaryTangentShift;
		float SecondaryTangentShift;
		float HairSaturation;
		float SpecularIndirectMult;
		float DiffuseIndirectMult;
		float BaseColorMult;
		float Transmission;
		uint EnableSelfShadow;
		float SelfShadowStrength;
		float SelfShadowExponent;
		float SelfShadowScale;
		uint HairMode;  // 0: Kajiya-Kay, 1: Marschner
		uint3 pad;
	};

	/** @brief Terrain Variation feature settings. */
	struct TerrainVariationSettings
	{
		uint enableLODTerrainTilingFix;  ///< 1 = apply variation to LOD terrain.
		uint enableMeshSupport;          ///< 1 = apply variation to eligible meshes.
		uint2 pad;
	};

	struct IBLSettings
	{
		uint EnableIBL;
		uint PreserveFogLuminance;
		uint pad0;
		float DALCAmount;
		float EnvIBLScale;
		float SkyIBLScale;
		float EnvIBLSaturation;
		float SkyIBLSaturation;
		float FogAmount;
		uint DALCMode;  // 0: Luminance Ratio, 1: Color Ratio, 2: DALC + Sky, 3: DALC + Sky (Directional)
		uint DisableInInteriors;
		uint EnableStaticIBL;
	};

	struct ExtendedTranslucencySettings
	{
		uint MaterialModel;  // [0,1,2,3] The MaterialModel
		float Reduction;     // [0, 1.0] The factor to reduce the transparency to matain the average transparency [0,1]
		float Softness;      // [0, 2.0] The soft remap upper limit [0,2]
		float Strength;      // [0, 1.0] The inverse blend weight of the effect
	};

	struct AdaptiveBalanceAppearanceSettings
	{
		float directionalSaturation;
		float directionalCurve;
		float ambientSaturation;
		float fogBrightness;
		float3 directionalTint;
		float cloudOpacity;
		float3 fogTint;
		float starsIntensity;
		float3 cloudTint;
		float starsCurve;
		float3 skyTopTint;
		float skyTopIntensity;
		float3 skyMiddleTint;
		float skyMiddleIntensity;
		float3 skyHorizonTint;
		float skyHorizonIntensity;
		float skyTopCurve;
		float skyMiddleCurve;
		float skyHorizonCurve;
		float skyStaticCurve;
		float3 skyStaticTint;
		float lightSpriteIntensity;
		float lightSpriteCurve;
		float particleIntensity;
		float particleDirectionalInfluence;
		float particleAmbientInfluence;
		float particlePointInfluence;
		float cloudShadowStrength;
		float godrayIntensity;
		float godrayOpacity;
		float3 godrayTint;
		float godrayTintAmount;
		float godraySaturation;
		float eyeSpecularBrightness;
		float eyeBrightness;
		float auroraIntensity;
		float auroraCurve;
		float moonCurve;
		float moonEdgeTrim;
		float padding;
		float sceneGammaOffset;
		float ambientGammaOffset;
		float directionalGammaOffset;
		float pointLightGammaOffset;
		float linearPointLightSaturation;
		float linearPointLightGammaOffset;
		float spotlightSaturation;
		float spotlightGammaOffset;
		float linearSpotlightSaturation;
		float linearSpotlightGammaOffset;
		float omnidirectionalBulbSaturation;
		float omnidirectionalBulbGammaOffset;
		float linearOmnidirectionalBulbSaturation;
		float linearOmnidirectionalBulbGammaOffset;
		float emissiveSaturation;
		float emissiveGammaOffset;
		float glowmapSaturation;
		float glowmapGammaOffset;
		float effectLightingSaturation;
		float effectLightingGammaOffset;
		float effectSaturation;
		float effectGammaOffset;
		float skyStaticSaturation;
		float skyStaticGammaOffset;
		float sunGlareSaturation;
		float sunGlareGammaOffset;
		float fogSaturation;
		float volumetricIntensity;
		float volumetricSaturation;
		float nonlinearPointLightSaturation;
		uint pointLightColorEnabled;
		float utilityPadding;
	};

	struct AdaptiveBalanceSettings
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
		uint useAmbientEffectLighting;
		float skyStaticTransparency;
		float effectBrightness;
		float skyStaticBrightness;
		float pointLightSaturation;
		float fireIntensity;
		float fireSaturation;
		float fireCurve;
		float pointLightCurve;
		float moonReflectionStrength;
		float2 padding;
		AdaptiveBalanceAppearanceSettings appearance;
		float3 imageSpaceTintColor;
		float imageSpaceTintAmount;
	};

	struct LinearLightingSettings
	{
		uint enableLinearLighting;
		uint isDirLightLinear;
		float dirLightMult;
		float lightGamma;
		float colorGamma;
		float emitColorGamma;
		float glowmapGamma;
		float ambientGamma;
		float fogGamma;
		float fogAlphaGamma;
		float effectGamma;
		float effectAlphaGamma;
		float skyGamma;
		float waterGamma;
		float vlGamma;
		float ambientMult;
		float vanillaDiffuseColorMult;
		float emitColorMult;
		float glowmapMult;
		float effectLightingMult;
		float membraneEffectMult;
		float bloodEffectMult;
		float projectedEffectMult;
		float deferredEffectMult;
		float otherEffectMult;
		uint enableAdaptiveBrightnessColorAdjustments;
		float cloudGamma;
		uint pad0;
	};

	struct TerrainBlendingSettings
	{
		uint Enabled;
		float TerrainCullDistance;
		float BlendStrength;
		uint LandscapeSeams;
	};

	struct TruePBRSettings
	{
		float VertexAOStrength;
		uint Enabled;
		uint2 pad;
	};

	struct FoliageLightingSettings
	{
		uint EnableFoliageScattering;
		uint EnableFoliageAmbientBoost;
		uint EnableFoliageAmbientFlip;
		float FoliageAmbientAmount;
		uint EnableGrassScattering;
		uint3 pad;
	};

	struct UnifiedWaterSettings
	{
		float ShallowFallbackStrength;
		float DeepConnectionProbeReachUnits;
		float DeepContextDepthUnits;
		float ShoreContactMinFadePixels;
		float3 WaterTintColor;
		float WaterTintStrength;
		float ShoreDepthBlendRangeUnits;
		float ShallowSurfaceDepthRangeUnits;
		float ShallowFallbackMaxDistance;
		float DeepContextTransitionUnits;
	};

	struct WaterAppearanceSettings
	{
		uint Enabled;
		float WaterBrightness;
		float GlobalReflectionAmount;
		float RefractionAmount;

		float SunSpecularMultiplier;
		float WaveAmplitude;
		float FresnelMin;
		float FresnelMax;

		float Muddiness;
		float CausticsStrength;
		float CausticsTiling;
		float CausticsSpeed;
		float CausticsDispersion;
		float ParallaxStrength;
		uint ParallaxQuality;
		float pad;
	};

	struct BloomSettings
	{
		uint Enabled;
		float EnhancementIntensity;
		float HaloRadius;
		float HaloSpread;

		float BloomSaturation;
		float3 BloomTint;
		float CompressionThreshold;
		float CompressionCeiling;
		float BlendWeight;
		float pad;
	};

#	if defined(SNOW_COVER) && defined(PSHADER)
	struct SnowCoverSettings
	{
		float Month;
		float TimeSnowing;
		float SnowingDensity;
		float SeasonalAltitude;

		uint EnableExpensiveFoliage;
		float SnowHeightOffset;
		uint2 pad;

		float RooftopSnow;
		float RooftopHeight;
		float RooftopExposure;
		uint rooftopPad;

		uint EnableGlints;
		uint EnableRooftops;
		uint EnableFoliageTint;
		uint EnableBoundsCulling;

		uint EnableSnowCover;
		uint AffectGrassTint;
		uint AffectTreeTint;
		float FoliageHeightOffset;

		float UVScale;
		float peakMainAngle;
		float peakAltAngle;
		float minAngle;

		float maxAngle;
		float mainSpec;
		float altSpec;
		float mapZscale;

		float2 mapScale;
		float2 mapOffset;

		float4 Glint;
		float4 MainTint;
		float4 AltTint;

		float BlendSmoothness;
		float WeatherFadeStart;
		float WeatherFadeEnd;
		float ObjectFadeStart;

		float ObjectFadeEnd;
		float ObjectFadeAmount;
		uint LandscapeSnowColorMask;
		uint pad2;

		uint FireMeltCount;
		float FireMeltStrength;
		float FireMeltRadiusScale;
		uint pad3;
		float4 FireMeltSpheres[8];
	};
#		if defined(WETTERNESS)
	struct SnowMeltSettings
	{
		uint count;
		uint enabled;
		uint unchangedFireMask;
		uint padding;
		float4 lightDryingHours;
		float4 heavyDryingHours;
		float4 states[32];
		uint4 fireParameters[32];
		float4 fires[256];
		float4 lightDryingAges[32];
		float4 heavyDryingAges[32];
		float4 maximumState;
	};
#		endif
#	endif

	struct SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
		float wetResponse;
		float3 noMapTransmissionProfile;
	};

	cbuffer FeatureData : register(b6)
	{
		GrassLightingSettings grassLightingSettings;
		CPMSettings extendedMaterialSettings;
		CubemapCreatorSettings cubemapCreatorSettings;
		TerraOccSettings terraOccSettings;
		LightLimitFixSettings lightLimitFixSettings;
		WetnessEffectsSettings wetnessEffectsSettings;
		WetternessSettings wetternessSettings;
		SkylightingSettings skylightingSettings;
		CloudShadowsSettings cloudShadowsSettings;
		LODBlendingSettings lodBlendingSettings;
		HairSpecularSettings hairSpecularSettings;
		TerrainVariationSettings terrainVariationSettings;
		IBLSettings iblSettings;
		ExtendedTranslucencySettings extendedTranslucencySettings;
		AdaptiveBalanceSettings adaptiveBalanceSettings;
		LinearLightingSettings linearLightingSettings;
		TerrainBlendingSettings terrainBlendingSettings;
		TruePBRSettings truePBRSettings;
		FoliageLightingSettings foliageLightingSettings;
		UnifiedWaterSettings unifiedWaterSettings;
		WaterAppearanceSettings waterAppearanceSettings;
		BloomSettings bloomSettings;
		SkinData skinData;
#	if defined(SNOW_COVER) && defined(PSHADER)
		SnowCoverSettings snowCoverSettings;
#		if defined(WETTERNESS)
		SnowMeltSettings snowMeltSettings;
#		endif
#	endif
	};

	static const uint LOD_BLENDING_FLAG_DISABLE_TERRAIN_VERTEX_COLORS = 1u;
	static const uint LOD_BLENDING_FLAG_ENABLED = 2u;

	bool IsLODBlendingEnabled()
	{
		return (lodBlendingSettings.Flags & LOD_BLENDING_FLAG_ENABLED) != 0;
	}

	bool ShouldDisableTerrainVertexColors()
	{
		return IsLODBlendingEnabled() &&
		       (lodBlendingSettings.Flags & LOD_BLENDING_FLAG_DISABLE_TERRAIN_VERTEX_COLORS) != 0;
	}

	Texture2D<float4> DepthTexture : register(t17);

	// Get a int3 to be used as texture sample coord. [0,1] in uv space
	int3 ConvertUVToSampleCoord(float2 uv, uint a_eyeIndex)
	{
		uv = Stereo::ConvertToStereoUV(uv, a_eyeIndex);
		uv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv);
		return int3(uv * BufferDim.xy, 0);
	}

	// Get a raw depth from the depth buffer. [0,1] in uv space
	float GetDepth(float2 uv, uint a_eyeIndex = 0)
	{
		return DepthTexture.Load(ConvertUVToSampleCoord(uv, a_eyeIndex)).x;
	}

	float GetScreenDepth(float depth)
	{
#	ifdef REVERSE_Z
		return CameraData.w / (CameraData.y + depth * CameraData.z);
#	else
		return (CameraData.w / (-depth * CameraData.z + CameraData.x));
#	endif
	}

	float4 GetScreenDepths(float4 depths)
	{
#	ifdef REVERSE_Z
		return CameraData.w / (CameraData.y + depths * CameraData.z);
#	else
		return (CameraData.w / (-depths * CameraData.z + CameraData.x));
#	endif
	}

	float GetScreenDepth(float2 uv, uint a_eyeIndex = 0)
	{
		float depth = GetDepth(uv, a_eyeIndex);
		return GetScreenDepth(depth);
	}

	// Returns water data for the tile containing worldPosition (camera-relative XY).
	// The .w component (water surface height) is stored in C++ as camera-relative Z of
	// eye 0 (left eye).  Pass eyeIndex to have .w corrected into the current eye's
	// camera-relative frame; defaults to 0 (no correction, backwards-compatible).
	float4 GetWaterData(float3 worldPosition, uint eyeIndex = 0)
	{
		float2 cellF = (((worldPosition.xy + FrameBuffer::CameraPosAdjust[0].xy)) / 4096.0) + 64.0;  // always positive
		int2 cellInt;
		float2 cellFrac = modf(cellF, cellInt);

		cellF = worldPosition.xy / float2(4096.0, 4096.0);  // remap to cell scale
		cellF += 2.5;                                       // 5x5 cell grid
		cellF -= cellFrac;                                  // align to cell borders
		cellInt = round(cellF);

		uint waterTile = (uint)clamp(cellInt.x + (cellInt.y * 5), 0, 24);  // remap xy to 0-24

		float4 waterData = float4(1.0, 1.0, 1.0, -2147483648);

		[flatten] if (cellInt.x < 5 && cellInt.x >= 0 && cellInt.y < 5 && cellInt.y >= 0)
			waterData = WaterData[waterTile];

#	if defined(VR)
		// Correct .w from eye-0 camera-relative Z to the current eye's camera-relative Z.
		// No-op when eyeIndex == 0 (both terms are identical).
		waterData.w += FrameBuffer::CameraPosAdjust[0].z - FrameBuffer::CameraPosAdjust[eyeIndex].z;
#	endif

		return waterData;
	}

	float3 GetAmbient(float3 normal)
	{
		return SphericalHarmonics::Unproject(AmbientSHR, AmbientSHG, AmbientSHB, normal);
	}

#endif  // PSHADER
}
#endif  // __SHARED_DATA_DEPENDENCY_HLSL__
