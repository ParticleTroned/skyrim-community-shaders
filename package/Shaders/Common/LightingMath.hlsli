#ifndef CSX_LIGHTING_MATH_HLSLI
#define CSX_LIGHTING_MATH_HLSLI

#include "Common/Math.hlsli"

float3 SafeNormalizeLighting(float3 v, float3 fallback, float minimumLengthSq = EPSILON_DIVISION)
{
	float lenSq = dot(v, v);
	return (lenSq > minimumLengthSq && lenSq == lenSq && lenSq < 1.0e16) ? v * rsqrt(lenSq) : fallback;
}

#endif
