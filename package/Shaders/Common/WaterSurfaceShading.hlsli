#ifndef COMMON_WATER_SURFACE_SHADING_HLSLI
#define COMMON_WATER_SURFACE_SHADING_HLSLI

#include "Common/Color.hlsli"

#ifdef PSHADER
// Tile 12 is the camera cell; the height fade also gives near-water views
// partial influence from Water Reflection Strength.
static const uint WaterReflectionCenterWaterTile = 12;
static const float WaterReflectionHeightFadeStart = -12000.0;
static const float WaterReflectionHeightFadeEnd = 8000.0;

float GetWaterReflectionHeightFade(uint eyeIndex)
{
	float cameraRelativeWaterHeight = SharedData::WaterData[WaterReflectionCenterWaterTile].w;
#	if defined(VR)
	cameraRelativeWaterHeight += FrameBuffer::CameraPosAdjust[0].z - FrameBuffer::CameraPosAdjust[eyeIndex].z;
#	endif

	if (cameraRelativeWaterHeight <= WATER_HEIGHT_NO_TILE_SENTINEL) {
		return 1.0;
	}

	float cameraHeightAboveWater = max(-cameraRelativeWaterHeight, 0.0);
	return saturate(
		(cameraHeightAboveWater - WaterReflectionHeightFadeStart) /
		(WaterReflectionHeightFadeEnd - WaterReflectionHeightFadeStart));
}

float3 ApplyWaterReflectionStrength(float3 baseColor, float3 finalReflectionColor, float reflectionAmount, uint eyeIndex)
{
	if (SharedData::lodBlendingSettings.WaterReflectionStrength < 0.0) {
		return finalReflectionColor;
	} else {
		float waterReflectionStrength = reflectionAmount * SharedData::lodBlendingSettings.WaterReflectionStrength;
		waterReflectionStrength = lerp(1.0, waterReflectionStrength, GetWaterReflectionHeightFade(eyeIndex));
		waterReflectionStrength = saturate(waterReflectionStrength);
		return lerp(baseColor, finalReflectionColor, waterReflectionStrength);
	}
}

float ApplyWaterFresnel(float viewAngle, float baseReflectance)
{
	float vanillaFresnel = (1 - baseReflectance) * pow(viewAngle, 5) + baseReflectance;
	float fresnel = vanillaFresnel;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		fresnel = lerp(
			SharedData::waterAppearanceSettings.FresnelMin,
			SharedData::waterAppearanceSettings.FresnelMax,
			vanillaFresnel);
	}
	return fresnel;
}

float3 ApplyUnifiedWaterBaseTint(float3 baseColor)
{
	float tintStrength = saturate(SharedData::unifiedWaterSettings.WaterTintStrength);
	float3 tintedColor = baseColor;
	[branch] if (!(tintStrength <= 0.0))
	{
		float3 baseColorLinear = Color::SkyrimGammaToLinear(max(baseColor, 0.0.xxx));
		float3 tintColorLinear = Color::SkyrimGammaToLinear(saturate(SharedData::unifiedWaterSettings.WaterTintColor));
		tintedColor = Color::LinearToSkyrimGamma(lerp(baseColorLinear, tintColorLinear, tintStrength));
	}
	return tintedColor;
}

float3 ApplyWaterAppearanceBrightness(float3 waterColor)
{
	float3 adjustedColor = waterColor;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		adjustedColor *= SharedData::waterAppearanceSettings.WaterBrightness;
	}
	return adjustedColor;
}

#endif
#endif
