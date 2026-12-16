#include "Common/DummyVSTexCoord.hlsl"
#include "Common/FrameBuffer.hlsli"
#include "Common/MotionBlur.hlsli"
#include "Common/ReflectionHit.hlsli"
#include "Common/ReverseZ.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/VR.hlsli"
#include "Common/VRReproject.hlsli"
#include "Common/VRStereoEffects.hlsli"

#if defined(UNIFIED_WATER) && defined(HORIZON_FIX)
#	include "Common/HorizonFix.hlsli"
#endif

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float4 Color: SV_Target0;
};

#if defined(PSHADER)
#	if defined(VR)
#		include "Common/FoveatedShaderDetail.hlsli"
#	endif

SamplerState NormalSampler : register(s0);
SamplerState ColorSampler : register(s1);
SamplerState DepthSampler : register(s2);
SamplerState AlphaSampler : register(s3);

Texture2D<float4> NormalTex : register(t0);
Texture2D<float4> ColorTex : register(t1);
Texture2D<float4> DepthTex : register(t2);
Texture2D<float4> AlphaTex : register(t3);

cbuffer PerGeometry : register(b2)
{
	float4 SSRParams : packoffset(c0);  // fReflectionRayThickness in x, fReflectionMarchingRadius in y, fAlphaWeight in z, 1 / fReflectionMarchingRadius in w
	float3 DefaultNormal : packoffset(c1);
};

static const int maxIterations = 64;
static const int maxBinaryIterations = 6;

static const float rayLength = 1.0;
#	ifdef UNIFIED_WATER
static const float maxValidDepth = 1.0 - 1e-6;
#	else
static const float maxValidDepth = 0.9999;
#	endif

/** Exclude invalid depth and the sky band without rounding sampled native depth. */
bool IsReflectionDepthValid(float rawDepth, float maximumDepth = maxValidDepth)
{
	if (!DepthOrder::IsSceneDepth(rawDepth))
		return false;
	return !FrameBuffer::IsNearerDepth(FrameBuffer::ToNativeDepth(maximumDepth), rawDepth);
}

#	if defined(VR)
static const int minFoveatedIterations = 16;
static const float kSSRFoveationDepthAgreeThreshold = 0.05f;
static const float kSSRFoveationBackCheckThresholdPixels = 1.0f;

float GetVRSSRFoveationWeight(float ssrFoveationMode, float2 eyeUv, uint eyeIndex)
{
	float2 centerOffset = eyeIndex == 0 ? SharedData::VRFoveationCenterOffsets.xy : SharedData::VRFoveationCenterOffsets.zw;
	return FoveatedEvaluateShaderDetailWeight(
		ssrFoveationMode,
		eyeUv,
		SharedData::VRFoveationData0.x,
		SharedData::VRFoveationData0.y,
		SharedData::VRFoveationData0.z,
		centerOffset);
}

bool ShouldEvaluateVRSSR(float detailWeight)
{
	return FoveatedIsShaderDetailActive(detailWeight);
}

int GetSSRRaymarchIterations(float foveationWeight)
{
	int iterationCount = (int)ceil(lerp((float)minFoveatedIterations, (float)maxIterations, saturate(foveationWeight)));
	return min(max(iterationCount, minFoveatedIterations), maxIterations);
}

int GetSSRBinaryIterations(int raymarchIterations)
{
	int iterationCount = (int)ceil(log2((float)raymarchIterations));
	return min(max(iterationCount, 1), maxBinaryIterations);
}
#	endif

/** Maps an eye-local ray sample to current-frame dynamic-resolution SBS coordinates. */
float2 ConvertRaySample(float2 raySample, uint eyeIndex, uint2 textureDimensions)
{
	float2 stereoUV = Stereo::ConvertToStereoUV(raySample, eyeIndex);
	float2 screenPosition = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(stereoUV);
#	if defined(VR)
	screenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
		screenPosition, eyeIndex, textureDimensions, FrameBuffer::DynamicResolutionParams1.xy);
#	endif
	return screenPosition;
}

/** Maps an eye-local ray sample to previous-frame dynamic-resolution SBS coordinates. */
float2 ConvertRaySamplePrevious(float2 raySample, uint eyeIndex)
{
	float2 stereoUV = Stereo::ConvertToStereoUV(raySample, eyeIndex);
	float2 screenPosition = FrameBuffer::GetPreviousDynamicResolutionAdjustedScreenPosition(stereoUV);
#	if defined(VR)
	screenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
		screenPosition, eyeIndex, AlphaTex, FrameBuffer::DynamicResolutionParams1.zw);
#	endif
	return screenPosition;
}

float4 GetReflectionColor(
	float3 projReflectionDirection,
	float3 projPosition,
	uint eyeIndex,
	uint2 depthTextureDimensions,
	uint2 normalTextureDimensions
#	if defined(VR)
	,
	int raymarchIterations,
	int binaryIterations,
	float foveationWeight
#	endif
)
{
	if (!isfinite(SSRParams.y) || SSRParams.y <= 0.0)
		return 0.0;
	float3 prevRaySample;
	float3 raySample = projPosition;

#	if defined(VR)
#		define SSR_RAYMARCH_ITERATIONS raymarchIterations
#		define SSR_BINARY_ITERATIONS binaryIterations
#		define SSR_FOVEATION_ALPHA_WEIGHT foveationWeight
#	else
#		define SSR_RAYMARCH_ITERATIONS maxIterations
#		define SSR_BINARY_ITERATIONS maxBinaryIterations
#		define SSR_FOVEATION_ALPHA_WEIGHT 1.0
#	endif

#	if defined(VR)
	[loop]
#	endif
		for (int i = 0; i < SSR_RAYMARCH_ITERATIONS; i++)
	{
		prevRaySample = raySample;
		raySample = projPosition + (float(i) / float(SSR_RAYMARCH_ITERATIONS)) * projReflectionDirection;

		float2 sampleUV;
		uint sampleEyeIndex;
		Stereo::ResolveMonoUVForEye(raySample, eyeIndex, sampleUV, sampleEyeIndex);

		if (FrameBuffer::IsOutsideFrame(sampleUV))
			return 0.0;

		float iterationRawDepth = DepthTex.SampleLevel(DepthSampler, ConvertRaySample(sampleUV, sampleEyeIndex, depthTextureDimensions), 0).x;
		if (!IsReflectionDepthValid(iterationRawDepth))
			continue;

#	if defined(UNIFIED_WATER) && defined(HORIZON_FIX)
		[branch]
#	endif
			if (FrameBuffer::IsNearerDepth(iterationRawDepth, raySample.z))
		{
#	if defined(UNIFIED_WATER) && defined(HORIZON_FIX)
			// Pre-water color at a water pixel is not a valid reflection surface.
			[branch] if (NormalTex.SampleLevel(NormalSampler, ConvertRaySample(sampleUV, sampleEyeIndex, normalTextureDimensions), 0).z > 0) continue;
#	endif
			float3 binaryMinRaySample = prevRaySample;
			float3 binaryMaxRaySample = raySample;
			float3 binaryRaySample = raySample;
			float depthThicknessFactor = 0.0;
			uint hitEyeIndex = sampleEyeIndex;

#	if defined(VR)
			[loop]
#	endif
				for (int k = 0; k < SSR_BINARY_ITERATIONS; k++)
			{
				binaryRaySample = lerp(binaryMinRaySample, binaryMaxRaySample, 0.5);

				Stereo::ResolveMonoUVForEye(binaryRaySample, eyeIndex, sampleUV, hitEyeIndex);
				iterationRawDepth = DepthTex.SampleLevel(DepthSampler, ConvertRaySample(sampleUV, hitEyeIndex, depthTextureDimensions), 0).x;
				bool validSample = IsReflectionDepthValid(iterationRawDepth);
#	if defined(UNIFIED_WATER) && defined(HORIZON_FIX)
				[branch] if (validSample)
					validSample = NormalTex.SampleLevel(NormalSampler, ConvertRaySample(sampleUV, hitEyeIndex, normalTextureDimensions), 0).z <= 0;
#	endif
				if (!validSample) {
					if (FrameBuffer::IsNearerDepth(iterationRawDepth, binaryRaySample.z))
						binaryMaxRaySample = binaryRaySample;
					else
						binaryMinRaySample = binaryRaySample;
					depthThicknessFactor = 0.0;
					continue;
				}

				// Compute expected depth vs actual depth
				depthThicknessFactor = 1.0 - saturate(abs(binaryRaySample.z - iterationRawDepth) / SSRParams.y);

				if (FrameBuffer::IsNearerDepth(iterationRawDepth, binaryRaySample.z))
					binaryMaxRaySample = binaryRaySample;
				else
					binaryMinRaySample = binaryRaySample;
			}

			// Fade based on ray length
			float ssrMarchingRadiusFadeFactor = 1.0 - saturate(length(binaryRaySample - projPosition) / rayLength);

			float2 uvResultScreenCenterOffset = sampleUV - 0.5;

#	ifdef VR
			float2 centerDistance = abs(uvResultScreenCenterOffset.xy * 2.0);

			// Make VR fades consistent by taking the closer of the two eyes
			// Based on concepts from https://cuteloong.github.io/publications/scssr24/
			// Keep the native sample: a round trip through standard depth loses distant precision.
			float2 otherEyeUvResultScreenCenterOffset = Stereo::ConvertMonoUVToOtherEye(float3(sampleUV, iterationRawDepth), hitEyeIndex).xy - 0.5;
			centerDistance = min(centerDistance, abs(otherEyeUvResultScreenCenterOffset * 2.0));
#	else
			float2 centerDistance = abs(uvResultScreenCenterOffset.xy * 2.0);
#	endif

			// Fade out around screen edges
			float centerDistanceFadeFactorX = smoothstep(0.0, 0.1, saturate(1.0 - centerDistance.x));
			float centerDistanceFadeFactorY = smoothstep(0.0, 0.5, saturate(1.0 - centerDistance.y));

			float fadeFactor = depthThicknessFactor * ssrMarchingRadiusFadeFactor * centerDistanceFadeFactorX * centerDistanceFadeFactorY;

			if (fadeFactor > 0.0) {
				// Depth, colour and water mask must refer to the same resolved eye sample.
				float2 finalSampleUV = sampleUV;
				uint finalEyeIndex = hitEyeIndex;

				float4 positionWS = float4(float2(finalSampleUV.x, 1.0 - finalSampleUV.y) * 2.0 - 1.0, iterationRawDepth, 1.0);
				positionWS = mul(FrameBuffer::CameraViewProjInverse[finalEyeIndex], positionWS);
				float hitReciprocalDepth = positionWS.w;
				if (!Finite::IsFinite(hitReciprocalDepth) || hitReciprocalDepth <= 0.0)
					return 0.0;
				positionWS.xyz /= positionWS.w;
				positionWS.w = 1.0;

				float4 rayClip = float4(binaryRaySample.xy * float2(2.0, -2.0) + float2(-1.0, 1.0), binaryRaySample.z, 1.0);
#	if defined(VR)
				[branch] if (finalEyeIndex != eyeIndex)
				{
					float4 rayPositionH = mul(FrameBuffer::CameraViewProjInverse[eyeIndex], rayClip);
					float3 hitPosition = positionWS.xyz + FrameBuffer::CameraPosAdjust[finalEyeIndex].xyz - FrameBuffer::CameraPosAdjust[eyeIndex].xyz;
					fadeFactor *= ReflectionHit::Confidence(rayPositionH, hitPosition);
				}
				else
#	endif
				{
					float rayReciprocalDepth = dot(FrameBuffer::CameraViewProjInverse[eyeIndex][3], rayClip);
					fadeFactor *= ReflectionHit::Confidence(rayReciprocalDepth, hitReciprocalDepth, positionWS.xyz);
				}
				[branch] if (fadeFactor <= 0.0) return 0.0;

#	if !defined(UNIFIED_WATER) || !defined(HORIZON_FIX)
				// The pre-water color buffer cannot supply a reflection from water itself.
				[branch] if (NormalTex.SampleLevel(NormalSampler, ConvertRaySample(finalSampleUV, finalEyeIndex, normalTextureDimensions), 0).z > 0) return 0.0;
#	endif

				uint2 colorTextureDimensions = uint2(1, 1);
#	if defined(VR)
				ColorTex.GetDimensions(colorTextureDimensions.x, colorTextureDimensions.y);
#	endif
				float2 colorScreenPosition = ConvertRaySample(finalSampleUV, finalEyeIndex, colorTextureDimensions);
				float3 color = ColorTex.SampleLevel(ColorSampler, colorScreenPosition, 0).xyz;

				// Compute camera motion vector
				float2 cameraMotionVector = MotionBlur::GetSSMotionVector(positionWS, positionWS, finalEyeIndex);

				// Reproject alpha from previous frame
				float2 reprojectedRaySample = finalSampleUV + cameraMotionVector;
				float4 alpha = 0.0;

				// Check that the reprojected data is within the frame
				if (!FrameBuffer::IsOutsideFrame(reprojectedRaySample.xy))
					alpha = float4(AlphaTex.SampleLevel(AlphaSampler, ConvertRaySamplePrevious(reprojectedRaySample.xy, finalEyeIndex), 0).xyz, 1.0);

				float3 reflectionColor = color + SSRParams.z * alpha.xyz * alpha.w;
				return float4(reflectionColor, fadeFactor * SSR_FOVEATION_ALPHA_WEIGHT);
			}

			return 0.0;
		}
	}

#	undef SSR_RAYMARCH_ITERATIONS
#	undef SSR_BINARY_ITERATIONS
#	undef SSR_FOVEATION_ALPHA_WEIGHT

	return 0.0;
}

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;
	psout.Color = 0;

#	ifndef ENABLESSR
	// Disable SSR raymarch
	return psout;
#	endif

	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(input.TexCoord);
	float2 uv = input.TexCoord;
	float2 screenPosition = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv);
	float2 normalScreenPosition = screenPosition;
	float2 depthScreenPosition = screenPosition;

	uv = Stereo::ConvertFromStereoUV(uv, eyeIndex);

	float ssrFoveationWeight = 1.0;
#	if defined(VR)
	uint2 depthTextureDimensions;
	DepthTex.GetDimensions(depthTextureDimensions.x, depthTextureDimensions.y);
	uint2 normalTextureDimensions;
	NormalTex.GetDimensions(normalTextureDimensions.x, normalTextureDimensions.y);
	normalScreenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
		screenPosition, eyeIndex, normalTextureDimensions, FrameBuffer::DynamicResolutionParams1.xy);
	depthScreenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
		screenPosition, eyeIndex, depthTextureDimensions, FrameBuffer::DynamicResolutionParams1.xy);
#	endif

	[branch] if (NormalTex.Sample(NormalSampler, normalScreenPosition).z <= 0)
	{
		return psout;
	}

	float3 viewNormal = DefaultNormal;

	float nativeDepth = DepthTex.SampleLevel(DepthSampler, depthScreenPosition, 0).x;
#	if defined(UNIFIED_WATER) && defined(HORIZON_FIX)
	[branch] if (!IsReflectionDepthValid(nativeDepth, HorizonFix::SkyDepthThreshold))
#	else
	[branch] if (!IsReflectionDepthValid(nativeDepth))
#	endif
	{
		return psout;
	}

#	if defined(VR)
	float ssrFoveationMode = SharedData::VRFoveationModes.x;
	[branch] if (ssrFoveationMode >= FOVEATED_SHADER_DETAIL_MODE_FEATHERED)
	{
		float ownFoveationWeight = GetVRSSRFoveationWeight(ssrFoveationMode, uv, eyeIndex);
		float otherFoveationWeight = ownFoveationWeight;
		bool otherFoveationValid = false;
		Stereo::StereoBilateralResult reprojection = Stereo::ReprojectToOtherEye(
			Stereo::ConvertToStereoUV(uv, eyeIndex), nativeDepth, eyeIndex, float2(depthTextureDimensions));
		[branch] if (reprojection.valid)
		{
			float2 otherEyeScreenPosition = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(
				FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(reprojection.otherStereoUV),
				1 - eyeIndex, depthTextureDimensions, FrameBuffer::DynamicResolutionParams1.xy);
			float otherDepth = DepthTex.SampleLevel(DepthSampler, otherEyeScreenPosition, 0).x;
			// Nonlinear depth alone can accept an occluder at a different distance.
			Stereo::FinalizeStereoBlend(reprojection, Stereo::ConvertToStereoUV(uv, eyeIndex), nativeDepth, otherDepth,
				eyeIndex, float2(depthTextureDimensions), kSSRFoveationDepthAgreeThreshold, 1.0f, kSSRFoveationBackCheckThresholdPixels);
			otherFoveationValid = DepthOrder::IsInteriorDepth(nativeDepth, 1e-5) && DepthOrder::IsInteriorDepth(otherDepth, 1e-5) &&
			                      reprojection.backCheckPassed && Stereo::IsReprojectionExact(reprojection, nativeDepth, otherDepth, kSSRFoveationDepthAgreeThreshold);
			otherFoveationWeight = GetVRSSRFoveationWeight(
				ssrFoveationMode, Stereo::ConvertFromStereoUV(reprojection.otherStereoUV, 1 - eyeIndex), 1 - eyeIndex);
		}
		ssrFoveationWeight = FoveatedCombineEyeWeights(ownFoveationWeight, otherFoveationWeight, otherFoveationValid);
		[branch] if (!ShouldEvaluateVRSSR(ssrFoveationWeight))
		{
			return psout;
		}
	}
#	endif

	float4 positionVS = float4(float2(uv.x, 1.0 - uv.y) * 2.0 - 1.0, nativeDepth, 1.0);
	positionVS = mul(FrameBuffer::CameraProjInverse[eyeIndex], positionVS);
	positionVS.xyz = positionVS.xyz / positionVS.w;

	float3 viewPosition = positionVS.xyz;
	float3 viewDirection = normalize(viewPosition);

	float3 reflectionDirection = reflect(viewDirection, viewNormal);
	float viewAttenuation = saturate(dot(viewDirection, reflectionDirection));
	[branch] if (viewAttenuation < 0)
	{
		return psout;
	}

	// Direct projection avoids cancellation between nearby screen positions.
	float4 clipReflectionDirection = mul(FrameBuffer::CameraProj[eyeIndex], float4(reflectionDirection, 0.0));
	float3 ndcPosition = float3(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), nativeDepth);
	float3 projReflectionDirection = clipReflectionDirection.xyz - ndcPosition * clipReflectionDirection.w;
	projReflectionDirection.xy *= float2(0.5, -0.5);
	float directionLengthSquared = dot(projReflectionDirection, projReflectionDirection);
	if (!isfinite(directionLengthSquared) || directionLengthSquared <= 0.0)
		return psout;
	projReflectionDirection *= rsqrt(directionLengthSquared) * rayLength;

	float3 projPosition = float3(uv, nativeDepth);

#	if defined(VR)
	int raymarchIterations = maxIterations;
	int binaryIterations = maxBinaryIterations;
	[branch] if (ssrFoveationWeight < 0.9999)
	{
		raymarchIterations = GetSSRRaymarchIterations(ssrFoveationWeight);
		binaryIterations = GetSSRBinaryIterations(raymarchIterations);
	}
	psout.Color = GetReflectionColor(
		projReflectionDirection, projPosition, eyeIndex, depthTextureDimensions, normalTextureDimensions,
		raymarchIterations, binaryIterations, ssrFoveationWeight);
#	else
	psout.Color = GetReflectionColor(projReflectionDirection, projPosition, eyeIndex, uint2(1, 1), uint2(1, 1));
#	endif

	return psout;
}
#endif
