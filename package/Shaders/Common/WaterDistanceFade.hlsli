#ifndef CSX_WATER_DISTANCE_FADE
#define CSX_WATER_DISTANCE_FADE

#include "Common/Finite.hlsli"

namespace WaterDistanceFade
{
	static const float StartDistance = 4096.0;
	static const float EndDistance = 8192.0;
	static const float ShallowColumnDepth = 96.0;
	static const float DeepColumnDepth = 192.0;

	/** Uses unsaturated vertical depth to preserve the shallow shoreline band. */
	float DepthWeight(float columnDepth)
	{
		return Finite::IsFinite(columnDepth) ? smoothstep(ShallowColumnDepth, DeepColumnDepth, columnDepth) : 1.0;
	}

	/** Keeps distance fading consistent across both eyes. */
	float DistanceWeight(float3 surfacePosition, float3 eyeToHeadOffset)
	{
		// A shared head origin prevents the two eyes from choosing different water colours.
		float viewDistance = length(surfacePosition + eyeToHeadOffset);
		if (!Finite::IsFinite(viewDistance))
			return 1.0;
		return smoothstep(StartDistance, EndDistance, viewDistance);
	}

	/** Preserves shoreline shallows while concealing incomplete terrain in distant, deeper water. */
	float Weight(float3 surfacePosition, float3 eyeToHeadOffset, float columnDepth)
	{
		return DepthWeight(columnDepth) * DistanceWeight(surfacePosition, eyeToHeadOffset);
	}

	/** Accounts for the refracted footprint without reopening an already concealed surface pixel. */
	float RefractionWeight(float surfaceWeight, float distanceWeight, float columnDepth)
	{
		// Invalid refraction hits use the undistorted sample and must retain its fade.
		if (!Finite::IsFinite(columnDepth) || columnDepth < 0.0)
			return surfaceWeight;
		return max(surfaceWeight, distanceWeight * DepthWeight(columnDepth));
	}
}

#endif
