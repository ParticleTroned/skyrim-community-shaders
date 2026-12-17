#ifndef VSHADER
#	define VSHADER
#endif
#define TERRAIN_DECAL_CLIP
#define TERRAIN_DECAL_FOLLOW
#define main TerrainNativeVertex
#include "Utility.hlsl"
#undef main
#include "TerrainTessellation/DecalProjection.hlsli"

[domain("quad")] VS_OUTPUT TerrainDS(TerrainFactors factors, float2 uv : SV_DomainLocation,
	const OutputPatch<TerrainControlPoint, 4> patch, uint primitive : SV_PrimitiveID) {
	TerrainDecalVertex projected;
	float3 weights;
	float previousDeltaZ;
	TerrainProjectDecal(uv, patch, primitive, factors, projected, weights, previousDeltaZ);
	VS_INPUT input = (VS_INPUT)0;
	input.PositionMS = projected.Position;
#ifdef TEXTURE
	input.TexCoord = projected.TexCoord.xy;
#endif
#ifdef NORMALS
	input.Normal = projected.Normal;
	input.Bitangent = projected.Bitangent;
#endif
#ifdef VC
	input.Color = projected.Color;
#endif
#ifdef VR
	input.InstanceID = patch[0].InstanceID;
#endif
	VS_OUTPUT result = TerrainNativeVertex(input);
	result.TerrainDecalClip = weights;
	return result;
}
