// This fixture invokes the production domain entry point as an ordinary helper.
#pragma warning(disable: 3554)
#ifdef TEST_LIGHTING
#	ifdef TEST_DECAL
#		define VC
#		include "TerrainTessellation/TerrainDecalLighting.hlsl"
#	else
#		define LANDSCAPE
#		include "TerrainTessellation/TerrainLighting.hlsl"
#	endif
#else
#	if TEST_SHADOW == 3
#		define RENDER_SHADOWMAP_PB
#	elif TEST_SHADOW != 0
#		define RENDER_SHADOWMAP
#		if TEST_SHADOW == 2
#			define RENDER_SHADOWMAP_CLAMPED
#		endif
#	else
#		define RENDER_DEPTH
#	endif
#	define ALPHA_TEST
#	define TEXTURE
#	define VC
#	ifdef TEST_DECAL
#		include "TerrainTessellation/TerrainDecalUtility.hlsl"
#	else
#		include "TerrainTessellation/TerrainUtility.hlsl"
#	endif
#endif

#ifndef TEST_DECAL
StructuredBuffer<float4> Controls : register(t1);
#endif

struct CaptureOutput
{
	float4 Position: SV_POSITION;
	float4 Previous: TEXCOORD10;
	float4 Native: TEXCOORD11;
	float4 Material: TEXCOORD12;
	float4 Tangent: TEXCOORD13;
	float4 Bitangent: TEXCOORD14;
	float4 Normal: TEXCOORD15;
};

TerrainControlPoint CaptureVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
#ifdef TEST_DECAL
	return TerrainVS(vertex, instance);
#else
	VS_INPUT input = (VS_INPUT)0;
	const float4 position = Controls[vertex];
#	ifdef TEST_LIGHTING
	input.Position = position;
	input.TexCoord0 = position.xy * 0.25;
	input.Normal = float4(0.5, 0.5, 1.0, 0.5);
	input.Bitangent = float4(0.5, 1.0, 0.5, 0.5);
#		ifdef TEST_MIRRORED_TANGENTS
	input.Bitangent.y = 0.0;
#		endif
#		if TEST_NATIVE_BASIS == 1
	const float blend = position.x < -128.0 ? 0.0 : 1.0;
	input.Position.w = 1.0 - blend;
	input.Normal = float4(float3(blend, 0.0, 1.0 - blend) * 0.5 + 0.5, blend * 0.5 + 0.5);
	input.Bitangent = float4(float3(0.0, 1.0 - blend, blend) * 0.5 + 0.5, 0.5);
#		elif TEST_NATIVE_BASIS == 2
	input.Normal = float4(128.0 / 255.0, 128.0 / 255.0, 1.0, 128.0 / 255.0);
	input.Bitangent = float4(128.0 / 255.0, 1.0, 128.0 / 255.0, 128.0 / 255.0);
#		elif TEST_NATIVE_BASIS == 3
	input.Position.w = 0.0;
	input.Normal = input.Bitangent = 0.5;
#		endif
	input.LandBlendWeights1 = float4(position.xy * 0.001 + 0.5, 0.25, 0.75);
	input.LandBlendWeights2 = 0.25;
#		ifdef TERRAIN_MATERIAL_DISPLACEMENT
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	input.LandBlendWeights2 = 0;
	input.TexCoord0 = (position.xy - TerrainQuadBounds.xy) / 128;
	if (TerrainMaterialBlend.z != 0) {
		const uint2 grid = (uint2)round(input.TexCoord0);
		const uint weight = 32 + (grid.x * 17 + grid.y * 29) % 160;
		input.LandBlendWeights1 = float4(weight, 255 - weight, 0, 0) / 255.0;
		input.TexCoord0 *= float2(.3125, .1875);
	}
#		endif
#	else
	input.PositionMS = position;
	input.TexCoord = position.xy * 0.25;
#	endif
	input.Color = (position.x + 256.0) * 0.001;
#	ifdef VR
	input.InstanceID = instance;
#	endif
	return TerrainVS(input);
#endif
}

[domain("quad")] CaptureOutput CaptureDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint, 4> patch, uint primitive : SV_PrimitiveID) {
	const TerrainControlPoint control = TerrainInterpolate(patch, uv);
#ifdef TEST_DECAL
	const VS_OUTPUT native = TerrainDS(factors, uv, patch, primitive);
#else
	const VS_OUTPUT native = TerrainDS(factors, uv, patch);
#endif
	CaptureOutput result = (CaptureOutput)0;
	result.Native = float4(control.Position.xyz, control.InstanceID);
#ifdef TEST_LIGHTING
	result.Position = native.Position;
	result.Previous = native.PreviousWorldPosition;
	result.Material = float4(native.TexCoord0.xy,
#	ifdef TEST_DECAL
		0.0,
#	else
		native.LandBlendWeights1.x,
#	endif
		native.Color.x);
#	if defined(TERRAIN_MATERIAL_DISPLACEMENT) && !defined(TEST_DECAL)
	result.Material = native.TerrainMaterial;
#	endif
	result.Tangent = float4(native.TBN0.x, native.TBN1.x, native.TBN2.x, 0.0);
	result.Bitangent = float4(native.TBN0.y, native.TBN1.y, native.TBN2.y, 0.0);
	result.Normal = float4(native.TBN0.z, native.TBN1.z, native.TBN2.z, 0.0);
#else
	result.Position = native.PositionCS;
	result.Material = float4(native.TexCoord1.zw, native.Alpha, 0.0);
#endif
#ifdef TEST_DECAL
	result.Tangent = float4(native.TerrainDecalClip, 0.0);
#endif
#ifdef VR
	result.Normal.w = native.ClipDistance;
#endif
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	result.Tangent.w = factors.Inside[0];
	result.Bitangent.w = primitive;
#endif
	return result;
}

	[maxvertexcount(3)] void CaptureGS(triangle CaptureOutput input[3], inout TriangleStream<CaptureOutput> stream)
{
	stream.Append(input[0]);
	stream.Append(input[1]);
	stream.Append(input[2]);
}
