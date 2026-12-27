#if defined(TEST_CAPTURE)
#	include "DynamicCubemaps/CaptureCommon.hlsli"
#else
#	define main ReflectionMain
#	include "ISReflectionsRayTracing.hlsl"
#	undef main
#endif

cbuffer TestInputs : register(b1)
{
	float3 RayStart;
	uint Eye;
	float3 Direction;
}

RWStructuredBuffer<float4> Result : register(u4);

[numthreads(1, 1, 1)] void main() {
#if defined(TEST_CAPTURE)
	float3 position, color;
	float2 uv;
	float weight;
	bool valid = SampleCaptureEye(Direction, Eye, position, color, uv, weight);
	Result[0] = float4(position, valid);
	Result[1] = float4(color, weight);
	Result[2] = float4(uv, 0, 0);
#else
	uint2 dimensions;
	DepthTex.GetDimensions(dimensions.x, dimensions.y);
	Result[0] = GetReflectionColor(Direction, RayStart, Eye, dimensions, dimensions
#	if defined(VR)
		,
		64, 6, 1.0
#	endif
	);
#endif
}

#if !defined(TEST_CAPTURE)
	PS_OUTPUT CheckFoveation(PS_INPUT input)
{
	input.TexCoord = Stereo::ConvertToStereoUV(RayStart.xy, Eye);
	return ReflectionMain(input);
}

	[numthreads(1, 1, 1)] void CheckResolve()
{
	float3 resolved;
	uint resolvedEye;
	bool valid = Stereo::ResolveMonoUVForEye(RayStart, Eye, resolved, resolvedEye);
	Result[0] = float4(resolved, valid);
	Result[1] = float4(resolvedEye, 0, 0, 0);
}
#endif
