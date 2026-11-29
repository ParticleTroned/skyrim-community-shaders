#ifndef CSX_LIGHT_ATTENUATION_HLSLI
#define CSX_LIGHT_ATTENUATION_HLSLI

#include "Common/Color.hlsli"

namespace LightAttenuation
{
	/// Decode legacy bulb falloff for the receiving draw's working space.
	float LegacyFalloff(float attenuation, uint lightFlags = 0)
	{
		// Falloff uses Skyrim's transfer curve, independent of RGB grading.
		// Particle and inverse-square sources retain their authored response.
		if (Color::UseLinearLightingColorAdjustments() &&
			(lightFlags & (POINT_LIGHT_FLAG_PARTICLE | POINT_LIGHT_FLAG_INVERSE_SQUARE)) == 0)
			return Color::SkyrimGammaToLinear(attenuation);
		return attenuation;
	}
}

#endif
