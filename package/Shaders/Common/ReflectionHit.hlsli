#ifndef CSX_REFLECTION_HIT
#define CSX_REFLECTION_HIT

#include "Common/Finite.hlsli"

namespace ReflectionHit
{
	static const float RelativeTolerance = 0.01;
	static const float MinimumTolerance = 1.0;

	float SeparationConfidence(float separationSquared, float hitDistanceSquared)
	{
		float toleranceSquared = max(MinimumTolerance * MinimumTolerance,
			hitDistanceSquared * (RelativeTolerance * RelativeTolerance));
		if (!Finite::IsFinite(separationSquared) || !Finite::IsFinite(toleranceSquared))
			return 0.0;
		return 1.0 - smoothstep(0.0, toleranceSquared, separationSquared);
	}

	/** Same-eye perspective samples share a ray, so their reciprocal depths determine separation. */
	float Confidence(float rayReciprocalDepth, float hitReciprocalDepth, float3 hitPosition)
	{
		if (!Finite::IsFinite(rayReciprocalDepth) || rayReciprocalDepth <= 0.0 ||
			!Finite::IsFinite(hitReciprocalDepth) || hitReciprocalDepth <= 0.0 || !all(Finite::IsFinite(hitPosition)))
			return 0.0;

		float relativeSeparation = (hitReciprocalDepth - rayReciprocalDepth) / rayReciprocalDepth;
		float hitDistanceSquared = dot(hitPosition, hitPosition);
		return SeparationConfidence(relativeSeparation * relativeSeparation * hitDistanceSquared, hitDistanceSquared);
	}

	/** Fades unresolved intersections using positions relative to the same eye. */
	float Confidence(float4 rayPositionH, float3 hitPosition)
	{
		if (!all(Finite::IsFinite(rayPositionH)) || rayPositionH.w <= 0.0 || !all(Finite::IsFinite(hitPosition)))
			return 0.0;

		float3 rayPosition = rayPositionH.xyz / rayPositionH.w;
		if (!all(Finite::IsFinite(rayPosition)))
			return 0.0;

		// A relative world-space bound stays consistent as the camera rotates.
		float3 separation = hitPosition - rayPosition;
		return SeparationConfidence(dot(separation, separation), dot(hitPosition, hitPosition));
	}
}

#endif
