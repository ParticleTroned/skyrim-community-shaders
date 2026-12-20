#ifndef WETTERNESS_HIGHLIGHTS_HLSLI
#define WETTERNESS_HIGHLIGHTS_HLSLI

#include "Common/BRDF.hlsli"

namespace Wetterness
{
	/** Keep the local-light lobe broad throughout a dark night, including flat ripple phases. */
	float GetPointLightRoughness(float roughness, float darkRippleMask, float darkNightFactor)
	{
		const float minPointLightRoughness = 0.18;
		return lerp(roughness, max(roughness, minPointLightRoughness), max(darkRippleMask, darkNightFactor));
	}

	/** Avoid cancellation at exact alignment while the nighttime roughness floor blends in. */
	float GetPointLightDistribution(float roughness, float NdotH)
	{
		return BRDF::D_GGX(roughness, NdotH);
	}

	/** Compress only the wet lobe's peak; its light colour, shadow and attenuation remain multiplicative. */
	float GetWetHighlightScale(float response, float reduction)
	{
		const float peakKnee = 0.25;
		const float peakLimit = 1.0;
		if (reduction <= 0.0 || response <= peakKnee)
			return 1.0;
		const float excess = response - peakKnee;
		const float compressed = peakKnee + excess / (1.0 + excess / (peakLimit - peakKnee));
		return lerp(1.0, compressed / max(response, peakKnee), reduction);
	}

	/** Limit wet reflection weights before irradiance so forward and deferred paths use the same units. */
	float3 CompressWetReflectance(float3 reflectance, float reduction)
	{
		float peak = max(reflectance.x, max(reflectance.y, reflectance.z));
		return reflectance * GetWetHighlightScale(peak, reduction);
	}
}

#endif
