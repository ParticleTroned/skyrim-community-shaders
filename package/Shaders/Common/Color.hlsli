#ifndef __COLOR_DEPENDENCY_HLSL__
#define __COLOR_DEPENDENCY_HLSL__

#include "Common/AdaptiveBalanceColorBounds.hlsli"
#include "Common/Math.hlsli"
#include "Common/PointLightFlags.hlsli"
#include "Common/SRGB.hlsli"
#include "Common/SharedData.hlsli"

#if defined(LL_COLOR_ADJUSTMENTS_USE_EXTRA_FLAGS)
#	include "Common/Permutation.hlsli"
#endif

#define ENABLE_LL SharedData::linearLightingSettings.enableLinearLighting
#define ENABLE_ADAPTIVE_BRIGHTNESS_COLOR_ADJUSTMENTS SharedData::linearLightingSettings.enableAdaptiveBrightnessColorAdjustments

// Object shaders opt into this so LL material/effect adjustments skip menu and
// out-of-world draws while image-space scene passes keep the global LL state.
#if defined(PSHADER) && defined(LL_COLOR_ADJUSTMENTS_USE_EXTRA_FLAGS)
#	define ENABLE_LL_COLOR_ADJUSTMENTS \
		(ENABLE_LL && ((Permutation::ExtraShaderDescriptor & (Permutation::ExtraFlags::InWorld | Permutation::ExtraFlags::InReflection)) != 0))
#	define ENABLE_ADAPTIVE_BRIGHTNESS_ADJUSTMENTS \
		(ENABLE_ADAPTIVE_BRIGHTNESS_COLOR_ADJUSTMENTS && ((Permutation::ExtraShaderDescriptor & (Permutation::ExtraFlags::InWorld | Permutation::ExtraFlags::InReflection)) != 0))
#else
#	define ENABLE_LL_COLOR_ADJUSTMENTS ENABLE_LL
#	define ENABLE_ADAPTIVE_BRIGHTNESS_ADJUSTMENTS ENABLE_ADAPTIVE_BRIGHTNESS_COLOR_ADJUSTMENTS
#endif

// Adaptive Brightness shares Linear Lighting's settings payload, but it must
// not enable Linear Lighting's color-space conversion path.
#define ENABLE_BRIGHTNESS_ADJUSTMENTS (ENABLE_LL_COLOR_ADJUSTMENTS || ENABLE_ADAPTIVE_BRIGHTNESS_ADJUSTMENTS)

#if defined(PSHADER) && defined(LIGHTING)
cbuffer LLPerGeometry : register(b8)
{
	float emissiveMult;
	float3 pad0;
};
#endif

#if defined(PSHADER) && defined(ADAPTIVE_BALANCE) && (defined(ADAPTIVE_BALANCE_WATER_POINT_LIGHT_DATA) || !defined(LIGHT_LIMIT_FIX))
#	if defined(ADAPTIVE_BALANCE_WATER_POINT_LIGHT_DATA)
cbuffer AdaptiveBalancePerGeometry : register(b7)
#	else
cbuffer AdaptiveBalancePerGeometry : register(b3)
#	endif
{
	uint4 AdaptiveBalancePointLightFlags0;
	uint4 AdaptiveBalancePointLightFlags1;
};
#endif

// Float limits
#define FLT_MIN asfloat(0x00800000)  // 1.175494351e-38f
#define FLT_MAX asfloat(0x7F7FFFFF)  // 3.402823466e+38f

namespace Color
{
	static float GammaCorrectionValue = 2.2;
	static const uint PointLightFlagLinear = POINT_LIGHT_FLAG_LINEAR;
	static const uint PointLightFlagSpot = POINT_LIGHT_FLAG_SPOT;
	static const uint PointLightFlagOmnidirectionalBulb = POINT_LIGHT_FLAG_OMNIDIRECTIONAL;
	static const uint PackedPointLightFlagVectorSize = 4;
	static const uint MaxVanillaPointLightFlags = 8;

	// Copyright 2019 Google LLC.
	// SPDX-License-Identifier: Apache-2.0
	// Polynomial approximation in GLSL for the Turbo colormap
	// Original LUT: https://gist.github.com/mikhailov-work/ee72ba4191942acecc03fe6da94fc73f
	// Authors: Anton Mikhailov (mikhailov@google.com), Ruofei Du (ruofei@google.com)
	// https://ai.googleblog.com/2019/08/turbo-improved-rainbow-colormap-for.html
	float3 TurboColormap(float x)
	{
		const float4 kRedVec4 = float4(0.13572138, 4.61539260, -42.66032258, 132.13108234);
		const float4 kGreenVec4 = float4(0.09140261, 2.19418839, 4.84296658, -14.18503333);
		const float4 kBlueVec4 = float4(0.10667330, 12.64194608, -60.58204836, 110.36276771);
		const float2 kRedVec2 = float2(-152.94239396, 59.28637943);
		const float2 kGreenVec2 = float2(4.27729857, 2.82956604);
		const float2 kBlueVec2 = float2(-89.90310912, 27.34824973);

		x = saturate(x);
		float4 v4 = float4(1.0, x, x * x, x * x * x);
		float2 v2 = v4.zw * v4.z;
		return float3(
			dot(v4, kRedVec4) + dot(v2, kRedVec2),
			dot(v4, kGreenVec4) + dot(v2, kGreenVec2),
			dot(v4, kBlueVec4) + dot(v2, kBlueVec2));
	}

	float RGBToLuminance(float3 color)
	{
		return dot(color, float3(0.2125, 0.7154, 0.0721));
	}

	float RGBToLuminanceAlternative(float3 color)
	{
		return dot(color, float3(0.3, 0.59, 0.11));
	}

	float RGBToLuminance2(float3 color)
	{
		return dot(color, float3(0.299, 0.587, 0.114));
	}

	float3 RGBToYCoCg(float3 color)
	{
		float tmp = 0.25 * (color.r + color.b);
		return float3(
			tmp + 0.5 * color.g,        // Y
			0.5 * (color.r - color.b),  // Co
			-tmp + 0.5 * color.g        // Cg
		);
	}

	float3 YCoCgToRGB(float3 color)
	{
		float tmp = color.x - color.z;
		return float3(
			tmp + color.y,
			color.x + color.z,
			tmp - color.y);
	}

	float3 Saturation(float3 color, float saturation)
	{
		float grey = RGBToLuminance(color);
		color.x = max(lerp(grey, color.x, saturation), 0.0f);
		color.y = max(lerp(grey, color.y, saturation), 0.0f);
		color.z = max(lerp(grey, color.z, saturation), 0.0f);
		return color;
	}

	float SkyrimGammaToLinear(float color)
	{
		return pow(abs(color), 1.6);
	}

	float LinearToSkyrimGamma(float color)
	{
		return pow(abs(color), 1.0 / 1.6);
	}

	float3 SkyrimGammaToLinear(float3 color)
	{
		return pow(abs(color), 1.6);
	}

	float3 LinearToSkyrimGamma(float3 color)
	{
		return pow(abs(color), 1.0 / 1.6);
	}

	float3 SrgbToLinear(float3 color)
	{
		return pow(abs(color), 2.2);
	}

	float3 LinearToSrgb(float3 color)
	{
		return pow(abs(color), 1.0 / 2.2);
	}

	float3 GammaToLinearSafe(float3 color)
	{
		return sign(color) * pow(abs(color), 2.2);
	}

	float3 LinearToGammaSafe(float3 color)
	{
		return sign(color) * pow(abs(color), 1.0 / 2.2);
	}

	// Rec. 709/sRGB and Rec. 2020 primary conversion matrices. Keep these in
	// the shared color module so every HDR image-space pass uses one canonical
	// transform pair.
	static const float3x3 BT709_2_BT2020 = {
		0.627403914928436279296875f, 0.3292830288410186767578125f, 0.0433130674064159393310546875f,
		0.069097287952899932861328125f, 0.9195404052734375f, 0.011362315155565738677978515625f,
		0.01639143936336040496826171875f, 0.08801330626010894775390625f, 0.895595252513885498046875f
	};

	static const float3x3 BT2020_2_BT709 = {
		1.66049098968505859375f, -0.58764111995697021484375f, -0.072849862277507781982421875f,
		-0.12455047667026519775390625f, 1.13289988040924072265625f, -0.0083494223654270172119140625f,
		-0.01815076358616352081298828125f, -0.100578896701335906982421875f, 1.11872971057891845703125f
	};

	float3 BT709ToBT2020(float3 color)
	{
		return mul(BT709_2_BT2020, color);
	}

	float3 BT2020ToBT709(float3 color)
	{
		return mul(BT2020_2_BT709, color);
	}

	bool UseLinearLightingColorAdjustments()
	{
#if defined(PSHADER) || defined(CSHADER) || defined(COMPUTESHADER)
		return ENABLE_LL_COLOR_ADJUSTMENTS;
#else
		return false;
#endif
	}

#if defined(PSHADER) || defined(CSHADER) || defined(COMPUTESHADER)
	// Attempt to match vanilla materials that are darker than PBR
	const static float PBRLightingScale = ENABLE_LL_COLOR_ADJUSTMENTS ? 1.0 : 0.65;

	// Attempt to normalise reflection brightness against DALC
	const static float ReflectionNormalisationScale = ENABLE_LL_COLOR_ADJUSTMENTS ? 1.0 : 0.65;

	const static float PBRLightingCompensation = ENABLE_LL_COLOR_ADJUSTMENTS ? 1.0 : Math::PI;

	// Linear Lighting Functions
	float3 LLGammaToLinear(float3 color)
	{
		[branch] if (ENABLE_LL_COLOR_ADJUSTMENTS)
			color = SkyrimGammaToLinear(color);
		return color;
	}

	float3 LLLinearToGamma(float3 color)
	{
		[branch] if (ENABLE_LL_COLOR_ADJUSTMENTS)
			color = LinearToSkyrimGamma(color);
		return color;
	}

	float3 PBRDiffuse(float3 color)
	{
		[branch] if (!ENABLE_LL_COLOR_ADJUSTMENTS)
			color = LinearToSrgb(color);
		return color;
	}

	/** Applies category gamma while retaining magnitude semantics at unit gamma. */
	float3 CategoryGamma(float3 color, float gamma)
	{
		float3 magnitude = abs(color);
		[branch] if (gamma != 1.0)
			magnitude = pow(magnitude, gamma);
		return magnitude;
	}

	float CategoryGamma(float value, float gamma)
	{
		float magnitude = abs(value);
		[branch] if (gamma != 1.0)
			magnitude = pow(magnitude, gamma);
		return magnitude;
	}

	float3 Diffuse(float3 color, bool pbrMaterial)
	{
		if (pbrMaterial)
			return PBRDiffuse(color);
		return ENABLE_LL_COLOR_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.colorGamma) * SharedData::linearLightingSettings.vanillaDiffuseColorMult : color;
	}

	float3 Diffuse(float3 color)
	{
#	if defined(TRUE_PBR)
		return Diffuse(color, true);
#	else
		return Diffuse(color, false);
#	endif
	}

	/// Explicit working-space and material context shared by pixel and compute lighting.
	float3 Light(float3 color, bool isLinear, bool preserveHDRIntensity, bool linearSpace, bool pbrMaterial)
	{
		[branch] if (linearSpace && !isLinear)
		{
			if (preserveHDRIntensity) {
				const float hdrScale = max(1.0f, max(abs(color.r), max(abs(color.g), abs(color.b))));
				color = CategoryGamma(color / hdrScale, SharedData::linearLightingSettings.lightGamma) * hdrScale;
			} else {
				color = CategoryGamma(color, SharedData::linearLightingSettings.lightGamma);
			}
		}
		if (pbrMaterial)
			return color * (linearSpace ? 1.0 : Math::PI);
		return color;
	}

	float3 Light(float3 color, bool isLinear = false, bool preserveHDRIntensity = false)
	{
#	if defined(TRUE_PBR)
		const bool pbrMaterial = true;
#	else
		const bool pbrMaterial = false;
#	endif
		return Light(color, isLinear, preserveHDRIntensity, ENABLE_LL_COLOR_ADJUSTMENTS, pbrMaterial);
	}

	float GetPointLightMultiplier(bool isLinear)
	{
		return isLinear ? SharedData::adaptiveBalanceSettings.linearPointLightMult : SharedData::adaptiveBalanceSettings.pointLightMult;
	}

	float GetPointLightTypeMultiplier(bool isLinear, uint lightFlags)
	{
		if ((lightFlags & PointLightFlagSpot) != 0)
			return isLinear ? SharedData::adaptiveBalanceSettings.linearSpotlightMult : SharedData::adaptiveBalanceSettings.spotlightMult;
		if ((lightFlags & PointLightFlagOmnidirectionalBulb) != 0)
			return isLinear ? SharedData::adaptiveBalanceSettings.linearOmnidirectionalBulbMult : SharedData::adaptiveBalanceSettings.omnidirectionalBulbMult;
		return 1.0f;
	}

	bool IsSceneColorDraw()
	{
#	if defined(PSHADER) && defined(LL_COLOR_ADJUSTMENTS_USE_EXTRA_FLAGS)
		return (Permutation::ExtraShaderDescriptor & (Permutation::ExtraFlags::InWorld | Permutation::ExtraFlags::InReflection)) != 0;
#	else
		return true;
#	endif
	}

#	include "Common/AdaptiveBalanceUtilityColor.hlsli"

	/// Canonical point-light transform; context is independent of the shader stage.
	float3 PointLight(float3 color, bool isLinear, uint lightFlags, bool preserveHDRIntensity, bool sceneColor, bool linearSpace, bool pbrMaterial)
	{
		const float curve = SharedData::adaptiveBalanceSettings.pointLightCurve;
		const float saturation = SharedData::adaptiveBalanceSettings.pointLightSaturation;
		const float2 utility = PointLightUtilityAdjustment(isLinear, lightFlags);
		const bool grade = sceneColor && (curve != 1.0 || saturation != 1.0 || utility.x != 1.0 || utility.y != 0.0);
		// Grade authored RGB before light conversion; neutral settings retain signed inputs.
		[branch] if (sceneColor && curve != 1.0)
			color = pow(max(color, 0.0), curve);
		color = Light(color, isLinear, preserveHDRIntensity, linearSpace, pbrMaterial);
		color = AdjustUtilityColor(color, utility.x, utility.y, linearSpace, sceneColor);
		if (grade)
			color = AdaptiveBalanceColorBounds::Intermediate(color, linearSpace);
		// Neutral profiles preserve the authored color without a gamma round trip.
		[branch] if (sceneColor && saturation != 1.0)
		{
			float3 linearColor = linearSpace ? color : GammaToLinearSafe(color);
			linearColor = Saturation(linearColor, saturation);
			color = linearSpace ? linearColor : LinearToGammaSafe(linearColor);
		}
		color *= ((linearSpace && !isLinear) ? Math::PI : 1.0f);
		if (sceneColor)
			color = color * GetPointLightMultiplier(isLinear) * GetPointLightTypeMultiplier(isLinear, lightFlags);
		return grade ? AdaptiveBalanceColorBounds::Output(color) : color;
	}

	/// Composed Adaptive Balance multiplier, excluding out-of-world object previews.
	float3 PointLight(float3 color, bool isLinear = false, uint lightFlags = 0, bool preserveHDRIntensity = false)
	{
#	if defined(TRUE_PBR)
		const bool pbrMaterial = true;
#	else
		const bool pbrMaterial = false;
#	endif
		return PointLight(color, isLinear, lightFlags, preserveHDRIntensity, IsSceneColorDraw(), ENABLE_LL_COLOR_ADJUSTMENTS, pbrMaterial);
	}

	float3 PointLightPreserveHDRIntensity(float3 color, bool isLinear = false, uint lightFlags = 0)
	{
		return PointLight(color, isLinear, lightFlags, true);
	}

	uint GetVanillaPointLightFlags(uint lightIndex)
	{
#	if defined(PSHADER) && defined(ADAPTIVE_BALANCE) && (defined(ADAPTIVE_BALANCE_WATER_POINT_LIGHT_DATA) || !defined(LIGHT_LIMIT_FIX))
		if (lightIndex >= MaxVanillaPointLightFlags)
			return 0;

		// Keep both ternary operands in range. The legacy HLSL compiler evaluates
		// both vector indices while unrolling Water's literal local-light loop.
		const uint componentIndex = lightIndex % PackedPointLightFlagVectorSize;
		return lightIndex < PackedPointLightFlagVectorSize ? AdaptiveBalancePointLightFlags0[componentIndex] : AdaptiveBalancePointLightFlags1[componentIndex];
#	else
		return 0;
#	endif
	}
#	if defined(LIGHTING)
	float3 EmitColor(float3 color)
	{
		// CategoryGamma grades magnitudes; the signed gain is restored after grading.
		if (ENABLE_LL_COLOR_ADJUSTMENTS)
			color = CategoryGamma(color / max(abs(emissiveMult), 1e-5), SharedData::linearLightingSettings.emitColorGamma);

		// The vanilla path does not require the Linear Lighting geometry buffer.
		color = AdjustUtilityColor(color, SharedData::adaptiveBalanceSettings.appearance.emissiveSaturation,
			SharedData::adaptiveBalanceSettings.appearance.emissiveGammaOffset);
		if (ENABLE_LL_COLOR_ADJUSTMENTS)
			color *= emissiveMult;
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? color * SharedData::linearLightingSettings.emitColorMult : color;
	}
#	endif

	float3 Glowmap(float3 color, bool pbrMaterial)
	{
		if (pbrMaterial)
			color = PBRDiffuse(color);
		else if (ENABLE_LL_COLOR_ADJUSTMENTS) {
			color = CategoryGamma(color, SharedData::linearLightingSettings.glowmapGamma);
		}

		color = AdjustUtilityColor(color, SharedData::adaptiveBalanceSettings.appearance.glowmapSaturation,
			SharedData::adaptiveBalanceSettings.appearance.glowmapGammaOffset);
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? color * SharedData::linearLightingSettings.glowmapMult : color;
	}

	float3 Glowmap(float3 color)
	{
#	if defined(TRUE_PBR)
		return Glowmap(color, true);
#	else
		return Glowmap(color, false);
#	endif
	}

	/// Engine ambient adjustments before selecting vanilla or image-based lighting.
	float3 Ambient(float3 color)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.ambientGamma) * SharedData::linearLightingSettings.ambientMult : color;
	}

	/// Scene adjustments include reflections and exclude out-of-world object previews.
	float AmbientBalanceMultiplier()
	{
		return IsSceneColorDraw() ? SharedData::adaptiveBalanceSettings.ambientMult : 1.0;
	}

	float3 Fog(float3 color)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.fogGamma) : color;
	}

	float FogAlpha(float alpha)
	{
		alpha = ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(alpha, SharedData::linearLightingSettings.fogAlphaGamma) : alpha;
		float intensity = IsSceneColorDraw() ? SharedData::adaptiveBalanceSettings.fogIntensity : 1.0;
		return intensity == 1.0 ? alpha : saturate(alpha * intensity);
	}

	float3 Effect(float3 color)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.effectGamma) : color;
	}

	float3 EffectMult(float3 color)
	{
		if (ENABLE_BRIGHTNESS_ADJUSTMENTS) {
#	if defined(MEMBRANE)
			color *= SharedData::linearLightingSettings.membraneEffectMult;
#	elif defined(BLOOD)
			color *= SharedData::linearLightingSettings.bloodEffectMult;
#	elif defined(PROJECTED_UV)
			color *= SharedData::linearLightingSettings.projectedEffectMult;
#	elif defined(DEFERRED)
			color *= SharedData::linearLightingSettings.deferredEffectMult;
#	else
			color *= SharedData::linearLightingSettings.otherEffectMult;
#	endif
		}
		return color;
	}

	float EffectLightingMult()
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? SharedData::linearLightingSettings.effectLightingMult : 1.0f;
	}

	float EffectAlpha(float alpha)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(alpha, SharedData::linearLightingSettings.effectAlphaGamma) : alpha;
	}

	float3 Sky(float3 color)
	{
#	if defined(CLOUDS)
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.cloudGamma) : color;
#	else
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.skyGamma) : color;
#	endif
	}

	float3 Water(float3 color)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.waterGamma) : color;
	}

	float3 VolumetricLighting(float3 color)
	{
		return ENABLE_BRIGHTNESS_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.vlGamma) : color;
	}

	float3 ColorToLinear(float3 color)
	{
		return ENABLE_LL_COLOR_ADJUSTMENTS ? CategoryGamma(color, SharedData::linearLightingSettings.colorGamma) : color;
	}

	/** Decodes projected texture colors into the active material's lighting space. */
	float3 ProjectedTextureColor(float3 color, bool linearInput = false)
	{
#	if defined(TRUE_PBR)
		[branch] if (!linearInput)
			color = SRGB::Decode(color);
		return PBRDiffuse(color);
#	else
		// Category gamma consumes encoded colors even when the view decoded them.
		[branch] if (linearInput)
			color = SRGB::Encode(color);
		return ColorToLinear(color);
#	endif
	}

	float3 RadianceToLinear(float3 color)
	{
		[branch] if (!ENABLE_LL_COLOR_ADJUSTMENTS)
			color = SkyrimGammaToLinear(color);
		return color;
	}

	float IrradianceToLinear(float color)
	{
		[branch] if (!ENABLE_LL_COLOR_ADJUSTMENTS)
			color = SkyrimGammaToLinear(color);
		return color;
	}

	float IrradianceToGamma(float color)
	{
		[branch] if (!ENABLE_LL_COLOR_ADJUSTMENTS)
			color = LinearToSkyrimGamma(color);
		return color;
	}

	float3 IrradianceToLinear(float3 color)
	{
		return ENABLE_LL_COLOR_ADJUSTMENTS ? color : SkyrimGammaToLinear(color);
	}

	float3 IrradianceToGamma(float3 color)
	{
		return ENABLE_LL_COLOR_ADJUSTMENTS ? color : LinearToSkyrimGamma(color);
	}

	float VanillaNormalization()
	{
		return ENABLE_LL_COLOR_ADJUSTMENTS ? 1.0 / Math::PI : 1.0f;
	}

	float VanillaDiffuseColorMult()
	{
		return ENABLE_LL_COLOR_ADJUSTMENTS ? SharedData::linearLightingSettings.vanillaDiffuseColorMult : 1.0f;
	}
#else
	const static float PBRLightingScale = 1.0;
	const static float ReflectionNormalisationScale = 1.0;
	const static float PBRLightingCompensation = Math::PI;

	float3 PBRDiffuse(float3 color)
	{
		return LinearToSrgb(color);
	}

	float3 Diffuse(float3 color)
	{
#	if defined(TRUE_PBR)
		return PBRDiffuse(color);
#	else
		return color;
#	endif
	}

	float3 Light(float3 color)
	{
#	if defined(TRUE_PBR)
		return color * Math::PI;  // Compensate for traditional Lambertian diffuse
#	else
		return color;
#	endif
	}
#endif

	/// Convert material energy to the colour space used by the current lighting pass.
	float3 LinearToPBRMaterial(float3 color)
	{
		return PBRDiffuse(color);
	}

	/// Decode material energy before combining physically layered lobes.
	float3 PBRMaterialToLinear(float3 color)
	{
		return UseLinearLightingColorAdjustments() ? color : SrgbToLinear(color);
	}

}

#include "Common/AdaptiveBalanceAppearance.hlsli"

#endif  //__COLOR_DEPENDENCY_HLSL__
