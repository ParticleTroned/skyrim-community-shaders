#ifndef VSHADER
#	define VSHADER
#endif
#define main TerrainNativeVertex
#include "Lighting.hlsl"
#undef main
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
	const TerrainControlPoint samplePosition = TerrainInterpolate(patch, uv);
	VS_INPUT input = (VS_INPUT)0;
	input.Position = samplePosition.Position;
	input.Position.z = TerrainHeight(samplePosition.Position.xyz, TerrainPlayerRange, TerrainSurface);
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
	const float previousHeight = TerrainHeight(samplePosition.Position.xyz, TerrainPreviousPlayerRange, TerrainPreviousSurface);
	const uint eyeIndex = Stereo::GetEyeIndexVS(samplePosition.InstanceID);
	result.PreviousWorldPosition.xyz += mul(PreviousWorld[eyeIndex], float4(0.0, 0.0, previousHeight - input.Position.z, 0.0));
	return result;
}
