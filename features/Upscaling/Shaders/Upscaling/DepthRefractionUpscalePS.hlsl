#include "Common/ReverseZ.hlsli"
#include "Upscaling/UpscaleVS.hlsl"

#if defined(PSHADER)
#	include "Common/FrameBuffer.hlsli"
#	include "Common/SharedData.hlsli"
#	include "Upscaling/StereoDepth.hlsli"

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float4 RefractionNormals: SV_TARGET0;
	float Depth: SV_Depth;
};

SamplerState LinearSampler : register(s0);

Texture2D<float4> RefractionNormals : register(t0);
Texture2D<float> DepthTex : register(t1);

#	include "Upscaling/VRStencil.hlsli"
// Both D24S8 and D32S8 stencil views expose their value in green.
Texture2D<uint2> StencilTex : register(t2);

cbuffer JitterCB : register(b0)
{
	float2 jitter;
	float useWideKernel;
	float pad0;
};

bool IsHiddenStencilFootprint(int4 taps)
{
	// Explicit loads preserve the 2x2 footprint on stencil formats without gather support.
	int2 low = taps.xy;
	int2 high = taps.zw;
	uint4 samples = uint4(
		StencilTex.Load(int3(low, 0)).g,
		StencilTex.Load(int3(high.x, low.y, 0)).g,
		StencilTex.Load(int3(low.x, high.y, 0)).g,
		StencilTex.Load(int3(high, 0)).g);
	return all(samples == VRStencil::HiddenArea);
}

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	float2 originalUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.TexCoord);

	// Remove jitter offset to get the correct sampling coordinates
	float2 uv = originalUV - (jitter * SharedData::BufferDim.zw);

	// Clamp within dynamic-resolution bounds (VR: preserve per-eye bounds).
	uv = FrameBuffer::ClampDynamicResolutionAdjustedScreenPosition(uv, input.TexCoord);

	// Reject only hidden-area pixels; nonzero material flags remain visible.
	int2 size = int2(SharedData::BufferDim.xy);
	int4 bounds = UpscaleDepth::EyeBounds(size, FrameBuffer::DynamicResolutionParams1.xy, Stereo::GetEyeIndexFromTexCoord(input.TexCoord));
	if (IsHiddenStencilFootprint(UpscaleDepth::Footprint(uv * size, bounds)))
		discard;

	psout.RefractionNormals = RefractionNormals.SampleLevel(LinearSampler, UpscaleDepth::ClampUV(uv, size, bounds), 0);
	psout.Depth = UpscaleDepth::Nearest(DepthTex, LinearSampler, uv, size, bounds, useWideKernel);

	return psout;
}

#endif
