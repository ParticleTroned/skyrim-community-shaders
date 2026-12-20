#ifndef DYNAMIC_CUBEMAPS_CAPTURE_COMMON_HLSLI
#define DYNAMIC_CUBEMAPS_CAPTURE_COMMON_HLSLI

#include "Common/ReverseZ.hlsli"
#include "DynamicCubemaps/CubemapCommon.hlsli"

#include "Common/Color.hlsli"
#include "Common/Finite.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/VR.hlsli"

RWTexture2DArray<float4> DynamicCubemap : register(u0);
RWTexture2DArray<float4> DynamicCubemapRaw : register(u1);
RWTexture2DArray<float4> DynamicCubemapPosition : register(u2);

struct CaptureLightingState
{
	float ReferenceLuminance;
	uint PendingResetMask;
	uint Reset;
	uint Initialized;
};

RWStructuredBuffer<CaptureLightingState> LightingState : register(u3);
Texture2D<float> DepthTexture : register(t0);
Texture2D<float4> ColorTexture : register(t1);

cbuffer UpdateData : register(b0)
{
	float3 CameraPosAdjustDelta;
	uint CaptureFlags;
	uint CaptureIndex;
	float CaptureDeltaTime;
	uint ResetCapture;
	uint CapturePadding;
}

static const float CaptureHistoryLifetime = 30.0;

float GetCaptureTime()
{
	// Sixteenth-second ticks remain exact in the half-float position texture.
	return floor(fmod(SharedData::Timer, 64.0) * 16.0) / 16.0;
}

bool CaptureHistoryExpired(float lastSeen)
{
	return CaptureDeltaTime >= CaptureHistoryLifetime || fmod(GetCaptureTime() - lastSeen + 64.0, 64.0) >= CaptureHistoryLifetime;
}

float3 AdjustCapturePosition(float3 position)
{
	return position + CameraPosAdjustDelta * 0.001;
}

bool CaptureGeometryMatches(float3 previousPosition, float3 position)
{
	return length(previousPosition - position) <= max(0.032, length(position) * 0.03);
}

float3 GetSamplingVector(uint3 texel)
{
	uint width, height, faces;
	DynamicCubemap.GetDimensions(width, height, faces);
	return GetCubemapSamplingVector(texel, float2(width, height));
}

float GetFrameEdgeMask(float2 uv)
{
	float2 edgeDistance = min(uv, 1.0 - uv);
	return smoothstep(0.015, 0.14, min(edgeDistance.x, edgeDistance.y));
}

bool SampleCaptureEye(float3 direction, uint eyeIndex, out float3 position, out float3 color, out float2 uv, out float weight)
{
	position = 0.0;
	color = 0.0;
	weight = 0.0;
	float3 viewDirection = FrameBuffer::WorldToView(direction, false, eyeIndex);
	uv = FrameBuffer::ViewToUV(viewDirection, false, eyeIndex);
	if (!all(Finite::IsFinite(uv)) || FrameBuffer::IsOutsideFrame(uv))
		return false;

	float forwardMask = 1.0 - smoothstep(-0.12, 0.55, viewDirection.z);
	forwardMask = smoothstep(0.0, 1.0, sqrt(saturate(forwardMask)));
	if ((CaptureFlags & 0x1u) != 0)
		forwardMask = 1.0;
	bool suppressSkyAndFrameEdge = (CaptureFlags & 0x2u) != 0;
	float edgeMask = suppressSkyAndFrameEdge ? GetFrameEdgeMask(uv) : 1.0;
	if (forwardMask <= 1e-3 || edgeMask <= 1e-3)
		return false;

#if defined(REFLECTIONS)
	bool excludeSky = suppressSkyAndFrameEdge;
#else
	bool excludeSky = true;
#endif
	uint width, height, colorWidth, colorHeight;
	DepthTexture.GetDimensions(width, height);
	ColorTexture.GetDimensions(colorWidth, colorHeight);
	if (width == 0 || height == 0 || width != colorWidth || height != colorHeight)
		return false;
	float2 dimensions = float2(width, height);
	float2 scale = FrameBuffer::DynamicResolutionParams1.xy;
	float3 inverseScaleAndLimit = FrameBuffer::DynamicResolutionParams2.xyz;
	if (!all(Finite::IsFinite(scale)) || any(scale <= 0.0) || any(scale > 1.0) ||
		!all(Finite::IsFinite(inverseScaleAndLimit)) || any(inverseScaleAndLimit <= 0.0) || inverseScaleAndLimit.z > scale.x)
		return false;
	uint2 activeDimensions = uint2(dimensions * scale);
	if (any(activeDimensions == 0))
		return false;
#if defined(VR)
	if (activeDimensions.x < 2)
		return false;
#endif
	float2 sampleUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(Stereo::ConvertToStereoUV(uv, eyeIndex), 0);
	if (!all(Finite::IsFinite(sampleUV)))
		return false;
	int2 samplePixel = int2(floor(sampleUV * dimensions));
#if defined(VR)
	// The shared integer viewport policy also assigns odd-width seam texels to one eye.
	samplePixel = Stereo::ClampToEyeBounds(samplePixel, eyeIndex, float2(activeDimensions));
#else
	samplePixel = clamp(samplePixel, int2(0, 0), int2(activeDimensions) - 1);
#endif
	float depth = DepthTexture.Load(int3(samplePixel, 0));
	if (!Finite::IsFinite(depth) || depth < 0 || depth > 1 || (excludeSky && (DepthOrder::Reversed ? depth <= 0 : depth >= 1)))
		return false;
	// Reconstruct from the selected texel's center, keeping colour and depth on one surface.
	float2 selectedSampleUV = (float2(samplePixel) + 0.5) / dimensions;
	uv = Stereo::ConvertFromStereoUV(FrameBuffer::GetDynamicResolutionUnadjustedScreenPosition(selectedSampleUV), eyeIndex);
	float nearValidity = smoothstep(0.75, 2.75, SharedData::GetScreenDepth(depth));
	if (!Finite::IsFinite(nearValidity) || nearValidity <= 1e-3)
		return false;
	float nearWeight = lerp(0.88, 1.0, nearValidity);
#if defined(REFLECTIONS)
	float skyMask = suppressSkyAndFrameEdge ? (1.0 - smoothstep(0.9988, 0.99997, FrameBuffer::ToStandardDepth(depth))) : 1.0;
#else
	float skyMask = 1.0 - smoothstep(0.9992, 0.99995, FrameBuffer::ToStandardDepth(depth));
#endif
	weight = forwardMask * nearWeight * edgeMask * skyMask;
	if (weight <= 1e-3)
		return false;

	// Reconstruct with unscaled eye UVs; only the texture lookup uses render scale.
	float4 positionCS = mul(FrameBuffer::CameraViewProjInverse[eyeIndex], float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0));
	if (!all(Finite::IsFinite(positionCS)) || positionCS.w <= 0.0)
		return false;
	position = positionCS.xyz / positionCS.w * 0.001;
	color = ColorTexture.Load(int3(samplePixel, 0)).rgb;
	return all(Finite::IsFinite(position)) && all(Finite::IsFinite(color));
}

bool SampleCapture(uint3 texel, out float3 position, out float3 color, out float2 uv)
{
	position = 0.0;
	color = 0.0;
	uv = 0.0;
	float totalWeight = 0.0;
	float3 direction = -GetSamplingVector(texel);
#if defined(VR)
	const uint eyeCount = 2;
#else
	const uint eyeCount = 1;
#endif
	[unroll] for (uint eye = 0; eye < eyeCount; eye++)
	{
		float3 eyePosition, eyeColor;
		float2 eyeUV;
		float weight;
		if (!SampleCaptureEye(direction, eye, eyePosition, eyeColor, eyeUV, weight))
			continue;
		position += eyePosition * weight;
		color += eyeColor * weight;
		uv += eyeUV * weight;
		totalWeight += weight;
	}
	if (totalWeight <= 0.0)
		return false;
	position /= totalWeight;
	uv /= totalWeight;
	color = Color::IrradianceToLinear(color / totalWeight);
	if (!all(isfinite(color)) || !all(isfinite(position)) || any(abs(position) > 65504.0))
		return false;
	color = clamp(color, 0.0, 65504.0);
	return true;
}

#endif
