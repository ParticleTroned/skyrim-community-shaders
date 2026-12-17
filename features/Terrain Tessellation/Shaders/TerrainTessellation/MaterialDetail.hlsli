#ifndef TERRAIN_MATERIAL_DETAIL_INCLUDED
#define TERRAIN_MATERIAL_DETAIL_INCLUDED

#include "Common/TerrainMaterialSubdivision.hlsli"

float TerrainMaterialPotential(float2 position)
{
	const int2 corner = (int2)round(clamp((position - TerrainQuadBounds.xy) / 128.0, 0.0, 16.0));
	const uint4 attributes = TerrainMaterialAttributes.Load(int3(corner, 0));
	const float4 first = TerrainUnpackWeights(attributes.y);
	const float2 second = TerrainUnpackWeights(attributes.z).xy;
	const float weights[6] = { first.x, first.y, first.z, first.w, second.x, second.y };
	float potential = 0;
	[unroll] for (uint layer = 0; layer < 6; ++layer)
		potential = max(potential, weights[layer] > TerrainMaterialLayerThreshold ? TerrainMaterialLayers[layer].x : 0.0);
	// Height blending can promote a small layer weight; retain its full authored bound.
	return potential * 0.05 * TerrainMaterialGeometry.x;
}

float TerrainMaterialActivity(float2 minimum, float2 maximum, bool previous)
{
	const float4 bounds = previous ? TerrainPreviousQuadBounds : TerrainQuadBounds;
	const float4 playerRange = previous ? TerrainPreviousPlayerRange : TerrainPlayerRange;
	const float4 surface = previous ? TerrainPreviousSurface : TerrainSurface;
	const float2 border = min(maximum - bounds.xy, bounds.zw - minimum);
	float influence = smoothstep(0.0, 128.0, min(border.x, border.y));
	if (playerRange.w > 0.0) {
		const float2 player = playerRange.xy - TerrainWorldOrigin.xy;
		const float distance = length(player - clamp(player, minimum, maximum));
		influence *= smoothstep(0.0, max(1.0, playerRange.w * surface.z), playerRange.w - distance);
	}
	return influence * (previous ? TerrainMaterialBlend.y : TerrainMaterialBlend.x);
}

float TerrainMaterialDetail(float3 first, float3 second, float potential)
{
	precise float factor = 1.0;
	[branch] if (potential > 0.0)
	{
		const float2 minimum = min(first.xy, second.xy), maximum = max(first.xy, second.xy);
		const float current = min(potential * TerrainMaterial.z, TerrainMaterialGeometry.w) * TerrainMaterialActivity(minimum, maximum, false);
		const float previous = TerrainPreviousMaterial.x > 0.0 ?
		                           min(potential * TerrainPreviousMaterial.z, TerrainMaterialGeometry.w) * TerrainMaterialActivity(minimum, maximum, true) :
		                           0.0;
		const float activity = max(current, previous);
		[branch] if (activity > 0.0)
		{
			const float distance = max(32.0, length((first + second) * 0.5 + TerrainWorldOrigin.xyz - TerrainEyePosition.xyz));
			const float pixelsPerUnit = max(TerrainSurface.w, TerrainPreviousSurface.w) / distance;
			const float errorPixels = max(0.125, TerrainQuality.z);
			TERRAIN_MATERIAL_FACTOR(TerrainMaterial.y, pixelsPerUnit, errorPixels, activity,
				max(maximum.x - minimum.x, maximum.y - minimum.y), factor);
		}
	}
	return factor;
}

#endif
