#ifndef CSX_TERRAIN_BLENDING_SURFACE_HLSLI
#define CSX_TERRAIN_BLENDING_SURFACE_HLSLI

#include "Common/Finite.hlsli"
#include "Common/SharedData.hlsli"

namespace TerrainBlending
{
	static const float ObjectNormalBlendDepth = 10.0;
	static const float DepthArithmeticTolerance = 4.0 * 1.1920928955078125e-7;

	/** Depth below the visible surface, excluding storage and reconstruction error. */
	float GetBuriedDepth(float rawDepth, float viewDepth)
	{
		if (!DepthOrder::IsSceneDepth(rawDepth) || !Finite::IsFinite(viewDepth) || viewDepth <= 0.0)
			return 0.0;

		float visibleDepth = SharedData::GetScreenDepth(rawDepth);
		if (!Finite::IsFinite(visibleDepth) || visibleDepth <= 0.0 || visibleDepth >= viewDepth)
			return 0.0;

#ifdef REVERSE_Z
		// Reversed scene depth stays R32_FLOAT; its next farther value is one ULP away.
		float fartherRawDepth = asfloat(asuint(rawDepth) - 1u);
#else
		float fartherRawDepth = saturate(rawDepth + 1.0 / 65535.0);
#endif
		float fartherDepth = SharedData::GetScreenDepth(fartherRawDepth);
		if (!Finite::IsFinite(fartherDepth) || fartherDepth < visibleDepth)
			return 0.0;

		float surfaceDepth = max(fartherDepth, visibleDepth + viewDepth * DepthArithmeticTolerance);
		return max(viewDepth - surfaceDepth, 0.0);
	}

	/** Match the terrain alpha transition, including the narrower VR default. */
	float GetObjectNormalBlend(float buriedDepth, float blendStrength)
	{
		return Finite::IsFinite(blendStrength) ? saturate(buriedDepth / (ObjectNormalBlendDepth * max(blendStrength, 0.001))) : 0.0;
	}
}
#endif
