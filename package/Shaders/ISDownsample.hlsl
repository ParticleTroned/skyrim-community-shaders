#include "Common/Color.hlsli"
#include "Common/DummyVSTexCoord.hlsl"
#include "Common/StereoFilter.hlsli"

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float4 Color: SV_Target0;
};

#if defined(PSHADER)
SamplerState SourceSampler : register(s0);
SamplerState PreviousFrameSourceSampler : register(s1);
SamplerState MotionVectorsSampler : register(s2);

Texture2D<float4> SourceTex : register(t0);
Texture2D<float4> PreviousFrameSourceTex : register(t1);
Texture2D<float4> MotionVectorsTex : register(t2);

cbuffer PerGeometry : register(b2)
{
	float2 TexelSize : packoffset(c0);
	float SamplesCount : packoffset(c0.z);
	bool CompensateJittering : packoffset(c0.w);
	float4 OffsetsAndWeights[StereoFilter::MaxTaps] : packoffset(c1);
};

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	// Offsets and reprojection must retain the output eye, including at the seam.
	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(input.TexCoord);
#	if defined(DYNAMIC_SOURCE)
	const bool dynamicSource = true;
#	else
	const bool dynamicSource = false;
#	endif
	float4 bounds = StereoFilter::SourceBounds(SourceTex, input.TexCoord, eyeIndex, dynamicSource);
	uint sampleCount = clamp(asuint(SamplesCount), 1u, StereoFilter::MaxTaps);

	float4 downsampledColor = 0;
	float luminance = 0;
	for (uint sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex) {
		float2 texCoord = OffsetsAndWeights[sampleIndex].xy * TexelSize.xy + input.TexCoord;
		if (dynamicSource)
			texCoord *= FrameBuffer::DynamicResolutionParams1.xy;
		texCoord = clamp(texCoord, bounds.xy, bounds.zw);
		float4 sourceColor = SourceTex.Sample(SourceSampler, texCoord);
#	if defined(DYNAMIC_SOURCE)
		downsampledColor += sourceColor;
#	else
		float sampleLuminance = Color::RGBToLuminanceAlternative(sourceColor.xyz);
		if (sampleLuminance > luminance) {
			downsampledColor = sourceColor;
			luminance = sampleLuminance;
		}
#	endif
	}
#	if defined(DYNAMIC_SOURCE)
	psout.Color = downsampledColor / sampleCount;
#	else
	if (CompensateJittering) {
		float2 adjustedTexCoord = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.TexCoord);
		adjustedTexCoord = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
			adjustedTexCoord, eyeIndex, MotionVectorsTex, FrameBuffer::DynamicResolutionParams1.xy);
		float2 motion = MotionVectorsTex.Sample(MotionVectorsSampler, adjustedTexCoord).xy;
		float2 previousTexCoord = input.TexCoord + motion;
		previousTexCoord = VRStereoEffects::ClampStereoUVToEyeTexel(previousTexCoord, eyeIndex, PreviousFrameSourceTex);
		float4 previousFrameColor =
			PreviousFrameSourceTex.Sample(PreviousFrameSourceSampler, previousTexCoord).xyzw;
		psout.Color = 0.5 * (previousFrameColor + downsampledColor);
	} else {
		psout.Color = downsampledColor;
	}
#	endif

	return psout;
}
#endif
