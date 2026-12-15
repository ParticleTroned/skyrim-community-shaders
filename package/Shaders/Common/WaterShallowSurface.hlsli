#ifndef CSX_WATER_SHALLOW_SURFACE
#define CSX_WATER_SHALLOW_SURFACE

#include "Common/Finite.hlsli"

namespace WaterShallowSurface
{
	/** Smoothly reveals shallow water without querying neighbouring depths. */
	float Weight(float columnDepth, float depthFootprint, float shoreDepth, float minimumPixels, float shallowDepth)
	{
		if (!Finite::IsFinite(columnDepth) || columnDepth <= 0.0)
			return 0.0;
		// The pixel minimum keeps steep banks from compressing the shore fade into a seam.
		float footprint = Finite::IsFinite(depthFootprint) ? max(depthFootprint, 0.0) : 0.0;
		float shoreRange = max(shoreDepth, minimumPixels * footprint);
		float shoreWeight = shoreRange > 1e-4 ? smoothstep(0.0, max(shoreRange, 1e-4), columnDepth) : 1.0;
		// Quintic interpolation makes both slope and curvature continuous at each endpoint.
		float x = saturate(columnDepth / shallowDepth);
		float deepWeight = 1.0 - x * x * x * (x * (x * 6.0 - 15.0) + 10.0);
		return shoreWeight * saturate(deepWeight);
	}
}

#endif
