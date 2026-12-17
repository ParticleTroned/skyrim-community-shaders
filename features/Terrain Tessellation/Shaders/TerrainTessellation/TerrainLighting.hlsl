#ifndef VSHADER
#	define VSHADER
#endif
#define main TerrainNativeVertex
#include "Lighting.hlsl"
#undef main
#if TERRAIN_CULLING_MODE > 0 && !defined(RENDER_SHADOWMAP_PB)
#	define TERRAIN_PATCH_CULLING
float4x4 TerrainCullProjection(uint eye)
{
	return mul(ViewProj[eye], float4x4(World[eye], float4(0, 0, 0, 1)));
}
#endif
#include "TerrainTessellation/Terrain.hlsli"

TerrainControlPoint TerrainVS(VS_INPUT input)
{
	TerrainControlPoint result = (TerrainControlPoint)0;
	result.Position = input.Position;
	result.TexCoord = input.TexCoord0;
	result.Normal = input.Normal;
	result.Bitangent = input.Bitangent;
	result.Color = input.Color;
	result.Weights1 = input.LandBlendWeights1;
	result.Weights2 = input.LandBlendWeights2;
#ifdef VR
	result.InstanceID = input.InstanceID;
#endif
	return result;
}

[domain("quad")] VS_OUTPUT TerrainDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint, 4> patch) {
	TerrainControlPoint samplePosition = TerrainInterpolate(patch, uv);
	float previousHeight;
	float4 material;
	TerrainDisplace(samplePosition, patch, uv, true, factors, previousHeight, material);
	VS_INPUT input = (VS_INPUT)0;
	input.Position = samplePosition.Position;
	input.TexCoord0 = samplePosition.TexCoord;
	input.Normal = samplePosition.Normal;
	input.Bitangent = samplePosition.Bitangent;
	input.Color = samplePosition.Color;
	input.LandBlendWeights1 = samplePosition.Weights1;
	input.LandBlendWeights2 = samplePosition.Weights2;
#ifdef VR
	input.InstanceID = samplePosition.InstanceID;
#endif
	VS_OUTPUT result = TerrainNativeVertex(input);
#ifdef TERRAIN_TESSELLATION
	result.TerrainMaterial = material;
#endif
	const uint eyeIndex = Stereo::GetEyeIndexVS(samplePosition.InstanceID);
	result.PreviousWorldPosition.xyz += mul(PreviousWorld[eyeIndex], float4(0.0, 0.0, previousHeight - input.Position.z, 0.0));
	return result;
}
