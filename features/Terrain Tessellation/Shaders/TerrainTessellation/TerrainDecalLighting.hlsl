#ifndef VSHADER
#	define VSHADER
#endif
#define TERRAIN_DECAL_CLIP
#define TERRAIN_DECAL_FOLLOW
#define main TerrainNativeVertex
#include "Lighting.hlsl"
#undef main

#include "TerrainTessellation/DecalProjection.hlsli"

[domain("quad")] VS_OUTPUT TerrainDS(TerrainFactors factors, float2 uv : SV_DomainLocation,
	const OutputPatch<TerrainControlPoint, 4> patch, uint primitive : SV_PrimitiveID) {
	TerrainDecalVertex projected;
	float3 weights;
	float previousDeltaZ;
	TerrainProjectDecal(uv, patch, primitive, factors, projected, weights, previousDeltaZ);
	VS_INPUT input = (VS_INPUT)0;
	input.Position = projected.Position;
	input.TexCoord0 = projected.TexCoord.xy;
	input.Normal = projected.Normal;
	input.Bitangent = projected.Bitangent;
#ifdef VC
	input.Color = projected.Color;
#endif
#ifdef VR
	input.InstanceID = patch[0].InstanceID;
#endif
	VS_OUTPUT result = TerrainNativeVertex(input);
	const uint eyeIndex = Stereo::GetEyeIndexVS(patch[0].InstanceID);
	const float3 previousDelta = mul((float3x3)TerrainToDecal, float3(0.0, 0.0, previousDeltaZ));
	result.PreviousWorldPosition.xyz += mul(PreviousWorld[eyeIndex], float4(previousDelta, 0.0));
	result.TerrainDecalClip = weights;
	return result;
}
