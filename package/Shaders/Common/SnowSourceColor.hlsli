#ifndef SNOW_SOURCE_COLOR_HLSLI
#define SNOW_SOURCE_COLOR_HLSLI

#include "Common/Color.hlsli"

namespace SnowSourceColor
{
	static const uint MaterialFlagShift = 18u;
	static const uint SeamFlagShift = 13u;
	/** Preserve a legacy snow source's diffuse controls when its terrain uses PBR. */
	float3 LegacyToPBRMaterial(float3 sampleColor, bool matchesSource)
	{
		float3 materialColor = sampleColor;
		[branch] if (matchesSource && SharedData::snowCoverSettings.EnableSnowCover && (SharedData::snowCoverSettings.LandscapeSnowColorMask & 3u) != 0 && ENABLE_LL_COLOR_ADJUSTMENTS)
			materialColor = Color::Diffuse(sampleColor, false);
		else materialColor = Color::SrgbToLinear(sampleColor / Color::PBRLightingScale);
		return materialColor;
	}
}

#endif
