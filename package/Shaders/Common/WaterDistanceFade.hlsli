#ifndef CSX_WATER_DISTANCE_FADE
#define CSX_WATER_DISTANCE_FADE

#include "Common/Finite.hlsli"

namespace WaterDistanceFade
{
	static const float StartDistance = 4096.0;
	static const float EndDistance = 8192.0;

	/** Fades terrain-dependent water optics before the native distant-water boundary. */
	float Weight(float3 surfacePosition, float3 eyeToHeadOffset)
	{
		// A shared head origin prevents the two eyes from choosing different water colours.
		float viewDistance = length(surfacePosition + eyeToHeadOffset);
		if (!Finite::IsFinite(viewDistance))
			return 1.0;
		return smoothstep(StartDistance, EndDistance, viewDistance);
	}
}

#endif
