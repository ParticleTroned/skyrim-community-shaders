#ifndef __SKYLIGHTING_DEPENDENCY_HLSL__
#define __SKYLIGHTING_DEPENDENCY_HLSL__

#include "Common/IrradianceScale.hlsli"
#include "Common/Math.hlsli"
#include "Common/Shading.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"
#include "Skylighting/RoofCoverage.hlsli"

namespace Skylighting
{
#if defined(SKYLIGHTING_PROBE_REGISTER)
	Texture3D<sh2> SkylightingProbeArray : register(SKYLIGHTING_PROBE_REGISTER);
#elif defined(PSHADER)
	Texture3D<sh2> SkylightingProbeArray : register(t50);
#endif

#if defined(SKYLIGHTING_SHADOW_VIS)
	Texture3D<float> ShadowVisibilityProbeArray : register(t53);
#endif

	const static sh2 UNIT_SH = float4(sqrt(4.0 * Math::PI), 0, 0, 0);
	const static float DEFAULT_PROBE_FIELD_SIZE = 4096.f * 2.5f;
	const static float FADE_MARGIN = 0.05;
	// Keep interpolation defined when every neighboring probe is behind the surface.
	const static float MIN_TANGENT_WEIGHT = 1e-3;

	bool IsEnabled()
	{
		return SharedData::skylightingSettings.Enabled != 0;
	}

	bool IsEnabled(SharedData::SkylightingSettings params)
	{
		return params.Enabled != 0;
	}

	sh2 GetUnoccludedProbe()
	{
		return UNIT_SH / 1e-10;
	}

	uint3 GetArrayDims(SharedData::SkylightingSettings params)
	{
		return max(params.ArrayDims.xyz, uint3(1, 1, 1));
	}

	/** Wraps a probe index whose components are less than twice the dimensions. */
	uint3 WrapProbeIndexOnce(uint3 index, uint3 arrayDims)
	{
		return index >= arrayDims ? index - arrayDims : index;
	}

	float3 GetArraySize(SharedData::SkylightingSettings params)
	{
		return max(params.ProbeFieldSize, DEFAULT_PROBE_FIELD_SIZE) * float3(1, 1, 0.5);
	}

	float3 GetCellSize(SharedData::SkylightingSettings params)
	{
		return GetArraySize(params) / float3(GetArrayDims(params));
	}

	/** Fades at the probe-grid edge using a position relative to eye zero. */
	float GetFadeOutFactor(float3 positionMS)
	{
		if (!IsEnabled())
			return 0.0;

		float3 positionMSAdjusted = positionMS - SharedData::skylightingSettings.PosOffset.xyz;
		float3 uvw = saturate(positionMSAdjusted / GetArraySize(SharedData::skylightingSettings) + .5);
		float3 dists = min(uvw, 1 - uvw);
		float edgeDist = min(dists.x, min(dists.y, dists.z));
		return saturate(edgeDist / FADE_MARGIN);
	}

	/** Fades specular and shadow visibility only at the horizontal volume edges. */
	float GetHorizontalFadeOutFactor(float3 positionMS)
	{
		return GetFadeOutFactor(float3(positionMS.xy, SharedData::skylightingSettings.PosOffset.z));
	}

	/** Keeps height-extended samples inside converged layers, in eye-zero-relative space. */
	float3 ClampToArrayHeight(float3 positionMS)
	{
		const float halfHeight = GetArraySize(SharedData::skylightingSettings).z * (0.5 - FADE_MARGIN);
		const float centreZ = SharedData::skylightingSettings.PosOffset.z;
		positionMS.z = clamp(positionMS.z, centreZ - halfHeight, centreZ + halfHeight);
		return positionMS;
	}

	float MixDiffuse(float visibility)
	{
		return lerp(SharedData::skylightingSettings.MinDiffuseVisibility, 1.0, visibility);
	}

	float MixSpecular(float visibility)
	{
		return lerp(SharedData::skylightingSettings.MinSpecularVisibility, 1.0, saturate(visibility));
	}

	float CosineLobeVisibility(sh2 skylightingSH, float3 normal, float fadeOutFactor)
	{
		float visibility = SphericalHarmonics::FuncProductIntegral(skylightingSH, SphericalHarmonics::EvaluateCosineLobe(normal)) / Math::PI;
		return lerp(1.0, saturate(visibility), fadeOutFactor);
	}

	float EvaluateDiffuse(sh2 skylightingSH, float3 normal, float fadeOutFactor = 1.0)
	{
		return MixDiffuse(CosineLobeVisibility(skylightingSH, normal, fadeOutFactor));
	}

	float EvaluateVisibility(sh2 skylightingSH, float fadeOutFactor = 1.0)
	{
		return MixSpecular(CosineLobeVisibility(skylightingSH, float3(0, 0, 1), fadeOutFactor));
	}

	float EvaluateSpecular(sh2 skylightingSH, sh2 specularLobe, float fadeOutFactor = 1.0)
	{
		float visibility = SphericalHarmonics::FuncProductIntegral(skylightingSH, specularLobe);
		visibility = lerp(1.0, saturate(visibility), fadeOutFactor);
		return MixSpecular(visibility);
	}

#if defined(PSHADER)
	void ApplySkylighting(inout float3 diffuseColor, inout float3 directionalAmbientColor, float3 albedo, float skylightingDiffuse)
	{
		if (!IsEnabled())
			return;

		float maxScale = 1.0;
		if (directionalAmbientColor.x > 0.0)
			maxScale = min(maxScale, diffuseColor.x / directionalAmbientColor.x);
		if (directionalAmbientColor.y > 0.0)
			maxScale = min(maxScale, diffuseColor.y / directionalAmbientColor.y);
		if (directionalAmbientColor.z > 0.0)
			maxScale = min(maxScale, diffuseColor.z / directionalAmbientColor.z);
		directionalAmbientColor *= maxScale;

		diffuseColor = max(0.0, diffuseColor - directionalAmbientColor);

		float3 multiBounceSkylighting = MultiBounceAO(Color::IrradianceToLinear(albedo), skylightingDiffuse);
		directionalAmbientColor = Color::ScaleIrradianceByLinear(directionalAmbientColor, multiBounceSkylighting);

		diffuseColor += directionalAmbientColor;
	}
#endif

#if defined(PSHADER) || defined(SKYLIGHTING_PROBE_REGISTER)
	float GetProbeTangentWeight(float3 probeOffset, float3 normalWS)
	{
		// Cubic probe cells preserve world-space direction in grid coordinates.
		return saturate(dot(probeOffset, normalWS) * rsqrt(max(dot(probeOffset, probeOffset), EPSILON_WEIGHT_SUM))) + MIN_TANGENT_WEIGHT;
	}

#	if defined(SKYLIGHTING_COVERAGE)
	/// Avoids roof classification when rejection cannot change the probe's weight.
	float GetRoofAdjustedTangentWeight(float tangentWeight, bool receiverCovered, uint3 probeIndex,
		float3 positionMS, float3 probeOffset, float3 cellSize, float roofDepth)
	{
		[branch] if (receiverCovered && tangentWeight != MIN_TANGENT_WEIGHT)
		{
			if (RoofCoverage::ProbeIsAboveRoof(probeIndex, positionMS + probeOffset * cellSize, roofDepth))
				tangentWeight = MIN_TANGENT_WEIGHT;
		}
		return tangentWeight;
	}
#	endif

	struct ShadowedSample
	{
		sh2 Probe;
		float Visibility;
	};

	/** Shares interpolation while excluding unused SH, coverage and shadow texture reads. */
	ShadowedSample SampleSurface(float3 positionMS, float3 normalWS, bool sampleProbe, bool sampleShadowVisibility)
	{
		ShadowedSample result = (ShadowedSample)0;
		result.Probe = GetUnoccludedProbe();
		result.Visibility = 1.0;
		const SharedData::SkylightingSettings params = SharedData::skylightingSettings;
		if (!IsEnabled(params) || SharedData::InInterior)
			return result;

		const uint3 arrayDims = GetArrayDims(params);
		const float3 arraySize = GetArraySize(params);
		const float3 cellSize = GetCellSize(params);
		positionMS += normalWS * cellSize * 0.5;
		float3 uvw = (positionMS - params.PosOffset.xyz) / arraySize + .5;
		if (any(uvw < 0) || any(uvw > 1))
			return result;

#	if defined(SKYLIGHTING_COVERAGE)
		float roofDepth = 0.0;
		bool receiverCovered = false;
		[branch] if (sampleProbe)
			receiverCovered = RoofCoverage::ReceiverIsCovered(positionMS, roofDepth);
#	endif
		float3 cellVxCoord = uvw * arrayDims;
		int3 cell000 = floor(cellVxCoord - 0.5);
		float3 trilinearPos = cellVxCoord - 0.5 - cell000;
		const uint3 lowerProbe = WrapProbeIndexOnce(uint3(max(cell000, 0)) + params.ArrayOrigin.xyz, arrayDims);
		const uint3 upperProbe = WrapProbeIndexOnce(uint3(max(cell000 + 1, 0)) + params.ArrayOrigin.xyz, arrayDims);
		sh2 shSum = 0;
		float shWeightSum = 0;
#	if defined(SKYLIGHTING_SHADOW_VIS)
		sampleShadowVisibility = sampleShadowVisibility && params.ShadowDataAvailable != 0;
		float shadowSum = 0;
		float shadowWeightSum = 0;
#	endif

		[unroll] for (int i = 0; i < 2; i++)
			[unroll] for (int j = 0; j < 2; j++)
				[unroll] for (int k = 0; k < 2; k++)
		{
			int3 cellOffset = int3(i, j, k);
			int3 cellID = cell000 + cellOffset;
			bool inGrid = all(cellID >= 0) && all((uint3)cellID < arrayDims);

			float3 probeOffset = cellOffset - trilinearPos;
			float3 trilinearWeights = 1 - abs(probeOffset);
			float triWeight = trilinearWeights.x * trilinearWeights.y * trilinearWeights.z;
			[branch] if (inGrid && triWeight > 0)
			{
				uint3 cellTexID = cellOffset == 0 ? lowerProbe : upperProbe;
				[branch] if (sampleProbe)
				{
					float tangentWeight = GetProbeTangentWeight(probeOffset, normalWS);
#	if defined(SKYLIGHTING_COVERAGE)
					tangentWeight = GetRoofAdjustedTangentWeight(tangentWeight, receiverCovered, cellTexID,
						positionMS, probeOffset, cellSize, roofDepth);
#	endif
					float shWeight = triWeight * tangentWeight;
					shSum = SphericalHarmonics::Add(shSum, SphericalHarmonics::Scale(SkylightingProbeArray[cellTexID], shWeight));
					shWeightSum += shWeight;
				}
#	if defined(SKYLIGHTING_SHADOW_VIS)
				[branch] if (sampleShadowVisibility)
				{
					shadowSum += ShadowVisibilityProbeArray[cellTexID] * triWeight;
					shadowWeightSum += triWeight;
				}
#	endif
			}
		}

		if (sampleProbe)
			result.Probe = SphericalHarmonics::Scale(shSum, rcp(shWeightSum + EPSILON_WEIGHT_SUM));
#	if defined(SKYLIGHTING_SHADOW_VIS)
		if (sampleShadowVisibility)
			result.Visibility = lerp(1.0, shadowSum / max(shadowWeightSum, EPSILON_WEIGHT_SUM), GetHorizontalFadeOutFactor(positionMS));
#	endif
		return result;
	}

	/** Samples normal-biased diffuse SH with the receiver's original height. */
	sh2 Sample(float3 positionMS, float3 normalWS)
	{
		return SampleSurface(positionMS, normalWS, true, false).Probe;
	}

	/** Reuses diffuse SH unless the specular receiver needs a different height. */
	sh2 SampleSpecular(sh2 diffuseSH, float3 positionMS, float3 normalWS, float fadeOutFactor)
	{
		if (fadeOutFactor <= 0.0 || !IsEnabled() || SharedData::InInterior)
			return GetUnoccludedProbe();
		const float3 clampedMS = ClampToArrayHeight(positionMS);
		[branch] if (clampedMS.z != positionMS.z) return Sample(clampedMS, normalWS);
		return diffuseSH;
	}

#	if defined(SKYLIGHTING_SHADOW_VIS)
	/** Extends shadow visibility in height while preserving diffuse SH and shared in-volume reads. */
	ShadowedSample SampleWithShadow(float3 positionMS, float3 normalWS, bool sampleShadowVisibility = true)
	{
		ShadowedSample result = (ShadowedSample)0;
		result.Visibility = 1.0;
		if (!sampleShadowVisibility || !IsEnabled() || SharedData::InInterior ||
			SharedData::skylightingSettings.ShadowDataAvailable == 0 || GetHorizontalFadeOutFactor(positionMS) <= 0.0) {
			result.Probe = Sample(positionMS, normalWS);
		} else {
			const float3 clampedMS = ClampToArrayHeight(positionMS);
			[branch] if (clampedMS.z == positionMS.z)
				result = SampleSurface(positionMS, normalWS, true, true);
			else
			{
				// Clamped shadow-only sampling needs neither SH loads nor roof classification.
				result = SampleSurface(clampedMS, normalWS, false, true);
				result.Probe = Sample(positionMS, normalWS);
			}
		}
		return result;
	}
#	endif

	float GetSkylightingDiffuse(sh2 skylightingSH, float3 positionMS, float3 evalNormal, float vertexAO = 1.0)
	{
		if (!IsEnabled() || SharedData::InInterior)
			return 1.0;

		float3 candidateNormal = float3(evalNormal.xy, max(0.0, evalNormal.z));
		float3 biasedNormal = dot(candidateNormal, candidateNormal) > 1e-6 ? normalize(candidateNormal) : float3(0, 0, 1);
		float skylightingDiffuse = EvaluateDiffuse(skylightingSH, biasedNormal, GetFadeOutFactor(positionMS));
		return saturate(skylightingDiffuse / max(vertexAO, EPSILON_DIVISION));
	}

	// Compute skylighting diffuse for a receiver biased to face upward (grass/foliage).
	// The result is pre-divided by vertexAO so that a subsequent multiply by vertexAO
	// yields min(skylightingDiffuse, vertexAO). Pass vertexAO = 1 to skip this compensation.
	float GetVertexSkylightingDiffuse(float3 positionMS, float3 normalWS, float vertexAO)
	{
		if (!IsEnabled() || SharedData::InInterior)
			return 1.0;

		sh2 skylightingSH = Sample(positionMS, normalWS);
		return GetSkylightingDiffuse(skylightingSH, positionMS, normalWS, vertexAO);
	}

	sh2 SampleNoBias(float3 positionMS)
	{
		const SharedData::SkylightingSettings params = SharedData::skylightingSettings;
		const uint3 arrayDims = GetArrayDims(params);
		const float3 arraySize = GetArraySize(params);
		sh2 unoccludedProbe = GetUnoccludedProbe();

		if (!IsEnabled(params) || SharedData::InInterior)
			return unoccludedProbe;

		float3 positionMSAdjusted = positionMS - params.PosOffset.xyz;
		float3 uvw = positionMSAdjusted / arraySize + .5;

		if (any(uvw < 0) || any(uvw > 1))
			return unoccludedProbe;

		float3 cellVxCoord = uvw * arrayDims;
		int3 cell000 = floor(cellVxCoord - 0.5);
		float3 trilinearPos = cellVxCoord - 0.5 - cell000;
		const uint3 lowerProbe = WrapProbeIndexOnce(uint3(max(cell000, 0)) + params.ArrayOrigin.xyz, arrayDims);
		const uint3 upperProbe = WrapProbeIndexOnce(uint3(max(cell000 + 1, 0)) + params.ArrayOrigin.xyz, arrayDims);

		sh2 sum = 0;
		float wsum = 0;
		[unroll] for (int i = 0; i < 2; i++)
			[unroll] for (int j = 0; j < 2; j++)
				[unroll] for (int k = 0; k < 2; k++)
		{
			int3 offset = int3(i, j, k);
			int3 cellID = cell000 + offset;
			bool inGrid = all(cellID >= 0) && all((uint3)cellID < arrayDims);

			float3 trilinearWeights = 1 - abs(offset - trilinearPos);
			float w = trilinearWeights.x * trilinearWeights.y * trilinearWeights.z;

			[branch] if (inGrid && w > 0)
			{
				uint3 cellTexID = offset == 0 ? lowerProbe : upperProbe;
				sh2 probe = SphericalHarmonics::Scale(SkylightingProbeArray[cellTexID], w);

				sum = SphericalHarmonics::Add(sum, probe);
				wsum += w;
			}
		}

		return SphericalHarmonics::Scale(sum, rcp(wsum + EPSILON_WEIGHT_SUM));
	}
#endif
}

#endif
