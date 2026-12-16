#ifndef CSX_WATER_SHALLOW_SURFACE
#define CSX_WATER_SHALLOW_SURFACE

#include "Common/Finite.hlsli"

namespace WaterShallowSurface
{
	/** Measures the undistorted scene column from the rasterized surface in the same eye space. */
	float ColumnDepth(float4 scenePositionH, float3 surfacePosition, float3 planeNormal)
	{
		float normalLength = length(planeNormal);
		if (!all(Finite::IsFinite(scenePositionH)) || !all(Finite::IsFinite(surfacePosition)) || scenePositionH.w <= 0.0 ||
			!Finite::IsFinite(normalLength) || normalLength <= 1e-6)
			return -1.0;
		float3 scenePosition = scenePositionH.xyz / scenePositionH.w;
		if (!all(Finite::IsFinite(scenePosition)))
			return -1.0;
		float columnDepth = abs(dot(scenePosition - surfacePosition, planeNormal / normalLength));
		return Finite::IsFinite(columnDepth) ? columnDepth : -1.0;
	}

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
