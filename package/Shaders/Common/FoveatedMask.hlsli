#ifndef FOVEATED_MASK_HLSLI
#define FOVEATED_MASK_HLSLI

#ifndef FOVEATED_CENTER_AREA_MIN
#	define FOVEATED_CENTER_AREA_MIN 0.25
#endif
#ifndef FOVEATED_CENTER_AREA_MAX
#	define FOVEATED_CENTER_AREA_MAX 1.0
#endif
#ifndef FOVEATED_CENTER_FEATHER_MIN
#	define FOVEATED_CENTER_FEATHER_MIN 1e-4
#endif
#ifndef FOVEATED_CENTER_HORIZONTAL_SCALE_MIN
#	define FOVEATED_CENTER_HORIZONTAL_SCALE_MIN 1.0
#endif
#ifndef FOVEATED_CENTER_HORIZONTAL_SCALE_MAX
#	define FOVEATED_CENTER_HORIZONTAL_SCALE_MAX 2.0
#endif
#ifndef FOVEATED_MASK_SHAPE_POWER
#	define FOVEATED_MASK_SHAPE_POWER 4
#endif

float FoveatedClampCenterArea(float centerScale)
{
	return clamp(centerScale, FOVEATED_CENTER_AREA_MIN, FOVEATED_CENTER_AREA_MAX);
}

float2 FoveatedComputeCenterUV(float2 centerOffset)
{
	return clamp(float2(0.5, 0.5) + centerOffset, float2(0.0, 0.0), float2(1.0, 1.0));
}

float FoveatedClampCenterHorizontalScale(float centerHorizontalScale)
{
	return clamp(centerHorizontalScale, FOVEATED_CENTER_HORIZONTAL_SCALE_MIN, FOVEATED_CENTER_HORIZONTAL_SCALE_MAX);
}

float2 FoveatedComputeMaskRadii(float centerScale, float centerHorizontalScale)
{
	float clampedCenterScale = FoveatedClampCenterArea(centerScale);
	float clampedCenterHorizontalScale = FoveatedClampCenterHorizontalScale(centerHorizontalScale);
	float2 radii = float2(clampedCenterScale * clampedCenterHorizontalScale * 0.5f, clampedCenterScale * 0.5f);
	return max(radii, FOVEATED_CENTER_FEATHER_MIN.xx);
}

float FoveatedComputeNormalizedFeather(float centerScale, float centerFeather, float centerHorizontalScale)
{
	float2 radii = FoveatedComputeMaskRadii(centerScale, centerHorizontalScale);
	float baseRadius = max(min(radii.x, radii.y), FOVEATED_CENTER_FEATHER_MIN);
	if (centerFeather <= 0.0)
		return 0.0;
	return max(centerFeather, FOVEATED_CENTER_FEATHER_MIN) / baseRadius;
}

float FoveatedComputeNormalizedDistance(float2 normalized)
{
	float2 absoluteNormalized = abs(normalized);
#if FOVEATED_MASK_SHAPE_POWER == 4
	float2 squared = absoluteNormalized * absoluteNormalized;
	float pNorm = squared.x * squared.x + squared.y * squared.y;
	return sqrt(sqrt(max(pNorm, 0.0)));
#else
	float shapePower = max((float)FOVEATED_MASK_SHAPE_POWER, 1.0);
	float invShapePower = 1.0 / shapePower;
	float pNorm = pow(absoluteNormalized.x, shapePower) + pow(absoluteNormalized.y, shapePower);
	return pow(max(pNorm, 0.0), invShapePower);
#endif
}

float FoveatedComputeMaskDistance(float2 eyeUv, float centerScale, float centerHorizontalScale, float2 centerOffset)
{
	float2 radii = FoveatedComputeMaskRadii(centerScale, centerHorizontalScale);
	float2 centerUv = FoveatedComputeCenterUV(centerOffset);
	float2 normalized = (eyeUv - centerUv) / radii;
	return FoveatedComputeNormalizedDistance(normalized);
}

float FoveatedComputeCenterBlendWeight(float2 eyeUv, float centerScale, float centerFeather, float centerHorizontalScale, float2 centerOffset)
{
	float normalizedFeather = FoveatedComputeNormalizedFeather(centerScale, centerFeather, centerHorizontalScale);
	float maskDistance = FoveatedComputeMaskDistance(eyeUv, centerScale, centerHorizontalScale, centerOffset);
	if (normalizedFeather <= 0.0)
		return maskDistance <= 1.0f ? 1.0f : 0.0f;
	return 1.0f - smoothstep(1.0f, 1.0f + normalizedFeather, maskDistance);
}

float FoveatedComputeCenterBlendWeight(float2 eyeUv, float centerScale, float centerFeather, float2 centerOffset)
{
	return FoveatedComputeCenterBlendWeight(eyeUv, centerScale, centerFeather, 1.0, centerOffset);
}

float FoveatedComputeCenterBlendWeight(float2 eyeUv, float centerScale, float centerFeather)
{
	return FoveatedComputeCenterBlendWeight(eyeUv, centerScale, centerFeather, float2(0.0, 0.0));
}

#endif
