#ifndef TERRAIN_DECAL_SURFACE_INCLUDED
#define TERRAIN_DECAL_SURFACE_INCLUDED

cbuffer TerrainDecalParameters : register(b4)
{
	float4 TerrainDecalCounts;
	float4 TerrainDecalFootprints[16];
	float4 TerrainPreviousDecalFootprints[16];
	row_major float3x4 TerrainToDecal;
};

#ifdef TERRAIN_DECAL_FOOTPRINTS
// xy is the world-space derivative; z is the displacement mask.
float3 TerrainFootprintMask(float2 position, bool previous)
{
	const uint count = (uint)(previous ? TerrainDecalCounts.y : TerrainDecalCounts.x);
	float3 result = float3(0.0, 0.0, 1.0);
	[loop] for (uint index = 0; index < count; ++index)
	{
		const float4 bounds = previous ? TerrainPreviousDecalFootprints[index] : TerrainDecalFootprints[index];
		const float2 delta = position - clamp(position, bounds.xy, bounds.zw);
		const float distance = length(delta);
		const float t = saturate(distance / TerrainDecalCounts.z);
		const float mask = t * t * (3.0 - 2.0 * t);
		const float2 gradient = delta / max(distance, 0.0001) * (6.0 * t * (1.0 - t) / TerrainDecalCounts.z);
		result.xy = result.xy * mask + result.z * gradient;
		result.z *= mask;
		if (result.z == 0.0)
			break;
	}
	return result;
}
#endif
#endif
