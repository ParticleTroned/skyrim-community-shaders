#ifndef UPSCALING_FOVEATED_EXTERIOR_HLSLI
#define UPSCALING_FOVEATED_EXTERIOR_HLSLI

#ifndef FOVEATED_MASK_HLSLI
#	include "Common/FoveatedMask.hlsli"
#endif

// Match FoveatedExterior::RectIsOutsideProtectedMask, including its boundary tolerance.
bool FoveatedOutsideProtectedSupport(float2 minUv, float2 maxUv, float centerScale, float centerFeather,
	float horizontalScale, float2 centerOffset, float2 paddingUv)
{
	float2 centerUv = FoveatedComputeCenterUV(centerOffset);
	float2 nearestUv = clamp(centerUv, minUv - paddingUv, maxUv + paddingUv);
	float support = 1.0f + FoveatedComputeNormalizedFeather(centerScale, centerFeather, horizontalScale) + 1e-4f;
#if FOVEATED_MASK_SHAPE_POWER == 4
	float2 normalized = (nearestUv - centerUv) / FoveatedComputeMaskRadii(centerScale, horizontalScale);
	float2 squared = normalized * normalized;
	float supportSquared = support * support;
	return dot(squared, squared) > supportSquared * supportSquared;
#else
	return FoveatedComputeMaskDistance(nearestUv, centerScale, horizontalScale, centerOffset) > support;
#endif
}

#endif
