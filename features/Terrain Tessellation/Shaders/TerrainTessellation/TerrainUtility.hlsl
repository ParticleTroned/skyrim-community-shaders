#ifndef VSHADER
#	define VSHADER
#endif
#define main TerrainNativeVertex
#include "Utility.hlsl"
#undef main
#if TERRAIN_CULLING_MODE > 0 && !defined(RENDER_SHADOWMAP_PB)
#	define TERRAIN_PATCH_CULLING
float4x4 TerrainCullProjection(uint eye)
{
	return mul(FrameBuffer::CameraViewProj[eye], World[eye]);
}
#endif
#include "TerrainTessellation/Terrain.hlsli"

TerrainControlPoint TerrainVS(VS_INPUT input)
{
	TerrainControlPoint result = (TerrainControlPoint)0;
	result.Position = input.PositionMS;
#ifdef TEXTURE
	result.TexCoord = input.TexCoord;
#endif
#ifdef NORMALS
	result.Normal = input.Normal;
	result.Bitangent = input.Bitangent;
#endif
#ifdef VC
	result.Color = input.Color;
#endif
#ifdef VR
	result.InstanceID = input.InstanceID;
#endif
	return result;
}

[domain("quad")] VS_OUTPUT TerrainDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint, 4> patch) {
	TerrainControlPoint samplePosition = TerrainInterpolate(patch, uv);
	float previousHeight;
#ifdef NORMALS
	TerrainDisplace(samplePosition, patch, uv, true, factors, previousHeight);
#else
	TerrainDisplace(samplePosition, patch, uv, false, factors, previousHeight);
#endif
	VS_INPUT input = (VS_INPUT)0;
	input.PositionMS = samplePosition.Position;
#ifdef TEXTURE
	input.TexCoord = samplePosition.TexCoord;
#endif
#ifdef NORMALS
	input.Normal = samplePosition.Normal;
	input.Bitangent = samplePosition.Bitangent;
#endif
#ifdef VC
	input.Color = samplePosition.Color;
#endif
#ifdef VR
	input.InstanceID = samplePosition.InstanceID;
#endif
	return TerrainNativeVertex(input);
}
