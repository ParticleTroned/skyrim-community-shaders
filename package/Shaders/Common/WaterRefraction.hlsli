#ifndef __WATER_REFRACTION_HLSLI__
#define __WATER_REFRACTION_HLSLI__

#include "Common/Finite.hlsli"
#include "Common/VR.hlsli"

namespace WaterRefraction
{

	/** Finds UV bounds whose depth and colour footprints stay in the selected eye. */
	bool TryGetUVBounds(float2 refractionRenderSize, float2 depthRenderSize, uint eyeIndex, out float2 minUV, out float2 maxUV)
	{
		minUV = maxUV = 0.0;
#ifdef VR
		const float2 minimumSize = float2(2, 1);
#else
		const float2 minimumSize = float2(1, 1);
#endif
		if (!all(isfinite(refractionRenderSize)) || !all(isfinite(depthRenderSize)) ||
			any(refractionRenderSize < minimumSize) || any(depthRenderSize < minimumSize))
			return false;

		float2 eyeMinUV = Stereo::ConvertToStereoUV(float2(0, 0), eyeIndex);
		float2 eyeMaxUV = Stereo::ConvertToStereoUV(float2(1, 1), eyeIndex);
		// Flooring the boundaries preserves physical texel centres at fractional render scales.
		minUV = max(
			(floor(eyeMinUV * refractionRenderSize) + 0.5) / refractionRenderSize,
			(floor(eyeMinUV * depthRenderSize) + 0.5) / depthRenderSize);
		maxUV = min(
			(floor(eyeMaxUV * refractionRenderSize) - 0.5) / refractionRenderSize,
			(floor(eyeMaxUV * depthRenderSize) - 0.5) / depthRenderSize);
		return all(minUV <= maxUV);
	}

	/** Measures thickness along the sampled ray; foreground hits retain the native fallback. */
	bool TryGetColumn(float4 hit, float4 plane, float fogDepth, out float3 position, out float4 distanceMul, out float columnDepth)
	{
		position = 0.0;
		distanceMul = 0.0;
		columnDepth = -1.0;
		if (!all(Finite::IsFinite(hit)) || hit.w <= 0.0 || !Finite::IsFinite(fogDepth) || fogDepth <= 0.0)
			return false;
		float3 candidate = hit.xyz / hit.w;
		float projectedDepth = -dot(candidate, plane.xyz);
		if (projectedDepth == 0.0)
			return false;
		float fraction = 1.0 - plane.w / projectedDepth;
		float2 distancesUnits = float2(length(candidate), abs(projectedDepth)) * fraction;
		float4 distances = distancesUnits.xxyy / fogDepth;
		if (fraction < 0.0 || !all(Finite::IsFinite(candidate)) || !all(Finite::IsFinite(distances)))
			return false;
		position = candidate;
		distanceMul = saturate(distances);
		// Fog saturation must not turn a deep column into shallow water.
		columnDepth = distancesUnits.y;
		return true;
	}

	/** Uses the undistorted position when projection fails, then bounds the sample footprint. */
	float2 ClampUV(float2 uv, float2 fallbackUV, float2 minUV, float2 maxUV)
	{
		if (!all(isfinite(uv)))
			uv = all(isfinite(fallbackUV)) ? fallbackUV : (minUV + maxUV) * 0.5;
		return clamp(uv, minUV, maxUV);
	}
}

#endif
