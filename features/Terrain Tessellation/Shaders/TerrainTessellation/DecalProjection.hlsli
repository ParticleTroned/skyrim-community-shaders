#ifndef TERRAIN_DECAL_PROJECTION_INCLUDED
#define TERRAIN_DECAL_PROJECTION_INCLUDED

#include "TerrainTessellation/Terrain.hlsli"

struct TerrainDecalVertex
{
	float4 Position;
	float4 TexCoord;
	float4 Normal;
	float4 Bitangent;
	float4 Color;
};
struct TerrainDecalPatch
{
	float4 Corners[4];
	TerrainDecalVertex Vertices[3];
	float4 Triangle[3];
};
StructuredBuffer<TerrainDecalPatch> TerrainDecalPatches : register(t1);

TerrainControlPoint TerrainVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
	TerrainControlPoint result = (TerrainControlPoint)0;
	result.Position = TerrainDecalPatches[vertex / 4].Corners[vertex % 4];
	result.InstanceID = instance;
	return result;
}

void TerrainProjectDecal(float2 uv, const OutputPatch<TerrainControlPoint, 4> patch, uint primitive, TerrainFactors factors,
	out TerrainDecalVertex projected, out float3 weights, out float previousHeight)
{
	const TerrainDecalPatch decal = TerrainDecalPatches[primitive];
	TerrainControlPoint samplePosition = TerrainInterpolate(patch, uv);
	const float2 a = decal.Triangle[0].xy;
	const float2 b = decal.Triangle[1].xy - a;
	const float2 c = decal.Triangle[2].xy - a;
	const float2 p = samplePosition.Position.xy - a;
	const float determinant = b.x * c.y - b.y * c.x;
	const float second = (p.x * c.y - p.y * c.x) / determinant;
	const float third = (b.x * p.y - b.y * p.x) / determinant;
	weights = float3(1.0 - second - third, second, third);
	const float offset = dot(weights, float3(decal.Triangle[0].z, decal.Triangle[1].z, decal.Triangle[2].z)) - samplePosition.Position.z;
	TerrainDisplace(samplePosition, patch, uv, false, factors, previousHeight);
	samplePosition.Position.z += offset;
	previousHeight += offset;
	projected.Position = float4(mul(TerrainToDecal, float4(samplePosition.Position.xyz, 1.0)), 0.0);
	projected.Position.w = dot(weights, float3(decal.Vertices[0].Position.w, decal.Vertices[1].Position.w, decal.Vertices[2].Position.w));
	projected.TexCoord = decal.Vertices[0].TexCoord * weights.x + decal.Vertices[1].TexCoord * weights.y + decal.Vertices[2].TexCoord * weights.z;
	projected.Normal = decal.Vertices[0].Normal * weights.x + decal.Vertices[1].Normal * weights.y + decal.Vertices[2].Normal * weights.z;
	projected.Bitangent = decal.Vertices[0].Bitangent * weights.x + decal.Vertices[1].Bitangent * weights.y + decal.Vertices[2].Bitangent * weights.z;
	projected.Color = decal.Vertices[0].Color * weights.x + decal.Vertices[1].Color * weights.y + decal.Vertices[2].Color * weights.z;
	previousHeight -= samplePosition.Position.z;
}

#endif
