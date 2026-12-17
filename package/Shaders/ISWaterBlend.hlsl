#include "Common/DummyVSTexCoord.hlsl"
#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/ReverseZ.hlsli"
#include "Common/VRStereoEffects.hlsli"

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float3 Color: SV_Target0;
	float4 Color1: SV_Target1;
};

#if defined(PSHADER)
SamplerState sourceSampler : register(s0);
SamplerState waterHistorySampler : register(s1);
SamplerState motionBufferSampler : register(s2);
SamplerState depthBufferSampler : register(s3);
SamplerState waterMaskSampler : register(s4);

Texture2D<float4> sourceTex : register(t0);
Texture2D<float4> waterHistoryTex : register(t1);
Texture2D<float4> motionBufferTex : register(t2);
Texture2D<float4> depthBufferTex : register(t3);
Texture2D<float4> waterMaskTex : register(t4);

cbuffer PerGeometry : register(b2)
{
	float4 NearFar_Menu_DistanceFactor : packoffset(c0);
};

namespace WaterBlend
{
	static const float WaterMaskThreshold = 1e-4f;
	static const float FullWaterCoverageThreshold = 1e-3f;

	float GetWaterCoverage(float waterMask)
	{
		return saturate((waterMask - WaterMaskThreshold) / (FullWaterCoverageThreshold - WaterMaskThreshold));
	}
}

float3 LogToLinear(float3 logColor)
{
	const float linearRange = 14.0f;
	const float linearGrey = 0.18f;
	const float exposureGrey = 444.0f;
	return exp2((logColor - exposureGrey / 1023.0) * linearRange) * linearGrey;
}

float3 LinearToLog(float3 linearColor)
{
	const float linearRange = 14.0f;
	const float linearGrey = 0.18f;
	const float exposureGrey = 444.0f;
	return log2(linearColor) / linearRange - log2(linearGrey) / linearRange + exposureGrey / 1023.0f;
}

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;
	float2 adjustedScreenPosition = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.TexCoord);
	float waterMask = waterMaskTex.Sample(waterMaskSampler, adjustedScreenPosition).z;
	if (waterMask < WaterBlend::WaterMaskThreshold) {
		discard;
	}

	float3 sourceColor = sourceTex.Sample(sourceSampler, adjustedScreenPosition).xyz;
	float2 motion = motionBufferTex.Sample(motionBufferSampler, adjustedScreenPosition).xy;
	// Reject eye-local history before stereo and resolution clamping erase its bounds.
	bool historyOutOfBounds;
	float2 motionScreenPosition = Stereo::ApplyVelocityToUV(input.TexCoord, motion, historyOutOfBounds);
	float2 motionAdjustedScreenPosition =
		FrameBuffer::GetPreviousDynamicResolutionAdjustedScreenPosition(motionScreenPosition);
#	ifdef VR
	// Valid coordinates still need a bilinear footprint confined to the rendered eye.
	motionAdjustedScreenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
		motionAdjustedScreenPosition, Stereo::GetEyeIndexFromTexCoord(input.TexCoord),
		waterHistoryTex, FrameBuffer::DynamicResolutionParams1.zw);
#	endif
	float4 waterHistory =
		waterHistoryTex.Sample(waterHistorySampler, motionAdjustedScreenPosition).xyzw;

	float3 finalColor = sourceColor;
	if (!historyOutOfBounds && all(isfinite(motion)) && waterHistory.w > 0.0 && all(isfinite(waterHistory))) {
		float historyFactor = 0.95;
		if (NearFar_Menu_DistanceFactor.z == 0) {
			float depth = FrameBuffer::ToStandardDepth(depthBufferTex.Sample(depthBufferSampler, adjustedScreenPosition).x);
			float distanceFactor = clamp(250 * ((-NearFar_Menu_DistanceFactor.x +
													(2 * NearFar_Menu_DistanceFactor.x * NearFar_Menu_DistanceFactor.y) /
														(-(depth * 2 - 1) *
																(NearFar_Menu_DistanceFactor.y - NearFar_Menu_DistanceFactor.x) +
															(NearFar_Menu_DistanceFactor.y + NearFar_Menu_DistanceFactor.x))) /
												   (NearFar_Menu_DistanceFactor.y - NearFar_Menu_DistanceFactor.x)),
				0.1, 0.95);
			historyFactor = NearFar_Menu_DistanceFactor.w * (distanceFactor * (waterMask * -0.85 + 0.95));
		}
		// Normalize coverage in encoded space so cleared texels cannot bias the decoded color.
		float historyCoverage = max(waterHistory.w, EPSILON_DIVISION);
		float3 encodedHistory = saturate(waterHistory.xyz / historyCoverage);
		float3 historyColor = LogToLinear(encodedHistory) - LogToLinear(0);
		// Keep the comparison continuous when HDR source values exceed the stored log range.
		float3 encodedSource = LinearToLog(sourceColor + LogToLinear(0));
		// FP16 rounding affects both premultiplied color and coverage, even after bilinear filtering.
		const float halfRelativeError = 1.0 / 1024.0;
		const float halfAbsoluteError = 1.0 / 16777216.0;
		float3 quantizationError = 2.0 * (encodedHistory * halfRelativeError + halfAbsoluteError / historyCoverage) / (1.0 - halfRelativeError);
		// Discount storage error continuously so constant water stays stable without a rejection edge.
		float3 historyDifference = abs(encodedSource - encodedHistory);
		float3 historyConfidence = saturate((historyDifference - quantizationError) / max(historyDifference, EPSILON_DIVISION));

		historyFactor *= waterHistory.w;
		finalColor = lerp(sourceColor, historyColor, historyFactor * historyConfidence);
	}

	float waterCoverage = WaterBlend::GetWaterCoverage(waterMask);
	// Premultiply encoded color because the history texture is filtered before decoding.
	psout.Color1 = float4(saturate(LinearToLog(finalColor + LogToLinear(0))) * waterCoverage, waterCoverage);
	psout.Color = finalColor;

	return psout;
}
#endif
