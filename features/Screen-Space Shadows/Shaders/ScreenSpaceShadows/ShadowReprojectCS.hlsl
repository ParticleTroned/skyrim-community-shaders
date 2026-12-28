// Optional VR path: transfer Eye 0's screen-space shadow into Eye 1 and
// skip the Eye 1 raymarch, falling back to the Eye 1 source on disocclusion.

#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/VR.hlsli"
#include "Common/VRReproject.hlsli"

#ifdef VR

#	if defined(TERRAIN_BLENDING) || defined(REVERSE_Z)
Texture2D<float> SrcDepthTexture : register(t0);
#	else
Texture2D<unorm float> SrcDepthTexture : register(t0);
#	endif
Texture2D<unorm float> SrcShadowTexture : register(t1);

RWTexture2D<unorm float> OutShadowTexture : register(u0);

cbuffer StereoSyncCB : register(b1)
{
	float2 FrameDim;
	float2 RcpFrameDim;
};

static const float kDepthAgreeThreshold = 0.05;
static const bool kUseUnjitteredStereoReprojection = true;

[numthreads(8, 8, 1)] void main(uint2 dtid : SV_DispatchThreadID) {
	if (any(dtid >= uint2(FrameDim)))
		return;

	float2 uv = (dtid + 0.5) * RcpFrameDim;
	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(uv);

	float sourceShadow = SrcShadowTexture[dtid];
	float depth = SrcDepthTexture[dtid];

	if (!DepthOrder::IsInteriorDepth(depth, 1e-5)) {
		OutShadowTexture[dtid] = sourceShadow;
		return;
	}

	if (SharedData::GetScreenDepth(depth) < VR_FP_Z) {
		OutShadowTexture[dtid] = sourceShadow;
		return;
	}

	if (eyeIndex == 0) {
		OutShadowTexture[dtid] = sourceShadow;
		return;
	}

	float result = sourceShadow;
	Stereo::StereoBilateralResult reprojection =
		Stereo::ReprojectToOtherEye(uv, depth, eyeIndex, FrameDim, kUseUnjitteredStereoReprojection);
	if (!reprojection.valid) {
		OutShadowTexture[dtid] = result;
		return;
	}

	float otherDepth = SrcDepthTexture[reprojection.otherPx];
	if (!DepthOrder::IsInteriorDepth(otherDepth, 1e-5) ||
		SharedData::GetScreenDepth(otherDepth) < VR_FP_Z ||
		!Stereo::IsReprojectionExact(reprojection, depth, otherDepth, kDepthAgreeThreshold)) {
		OutShadowTexture[dtid] = result;
		return;
	}

	result = SrcShadowTexture[reprojection.otherPx];
	OutShadowTexture[dtid] = result;
}

#endif  // VR
