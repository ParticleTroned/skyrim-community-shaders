// This fixture invokes the production domain entry point as an ordinary helper.
#pragma warning(disable: 3554)
#ifdef TEST_LIGHTING
#	define LANDSCAPE
#	include "TerrainTessellation/TerrainLighting.hlsl"
#else
#	define RENDER_DEPTH
#	define ALPHA_TEST
#	define TEXTURE
#	define VC
#	include "TerrainTessellation/TerrainUtility.hlsl"
#endif

StructuredBuffer<float4> Controls : register(t1);

struct CaptureOutput
{
	float4 Position: SV_POSITION;
	float4 Previous: TEXCOORD10;
	float4 Native: TEXCOORD11;
	float4 Material: TEXCOORD12;
};

TerrainControlPoint CaptureVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
	VS_INPUT input = (VS_INPUT)0;
	const float4 position = Controls[vertex];
#ifdef TEST_LIGHTING
	input.Position = position;
	input.TexCoord0 = position.xy * 0.25;
	input.Normal = float4(0.5, 0.5, 1.0, 0.5);
	input.Bitangent = float4(0.5, 1.0, 0.5, 0.5);
	input.LandBlendWeights1 = float4(position.xy * 0.001 + 0.5, 0.25, 0.75);
	input.LandBlendWeights2 = 0.25;
#else
	input.PositionMS = position;
	input.TexCoord = position.xy * 0.25;
#endif
	input.Color = (position.x + 256.0) * 0.001;
#ifdef VR
	input.InstanceID = instance;
#endif
	return TerrainVS(input);
}

[domain("quad")] CaptureOutput CaptureDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint, 4> patch) {
	const TerrainControlPoint control = TerrainInterpolate(patch, uv);
	const VS_OUTPUT native = TerrainDS(factors, uv, patch);
	CaptureOutput result = (CaptureOutput)0;
	result.Native = float4(control.Position.xyz, control.InstanceID);
#ifdef TEST_LIGHTING
	result.Position = native.Position;
	result.Previous = native.PreviousWorldPosition;
	result.Material = float4(native.TexCoord0.xy, native.LandBlendWeights1.x, native.Color.x);
#else
	result.Position = native.PositionCS;
	result.Material = float4(native.TexCoord1.zw, native.Alpha, 0.0);
#endif
	return result;
}

	[maxvertexcount(3)] void CaptureGS(triangle CaptureOutput input[3], inout TriangleStream<CaptureOutput> stream)
{
	stream.Append(input[0]);
	stream.Append(input[1]);
	stream.Append(input[2]);
}
