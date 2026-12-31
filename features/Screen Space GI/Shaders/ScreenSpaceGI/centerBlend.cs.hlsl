#include "ScreenSpaceGI/common.hlsli"

Texture2D<half> srcBaseAo : register(t0);
Texture2D<half> srcCenterAo : register(t4);

RWTexture2D<half> outAo : register(u0);

[numthreads(8, 8, 1)] void main(const uint2 dtid : SV_DispatchThreadID)
{
	const uint2 dispatchOffset = uint2(CenterDispatchOffsetX, CenterDispatchOffsetY);
	const uint2 dispatchSize = uint2(CenterDispatchSizeX, CenterDispatchSizeY);
	if (any(dtid >= dispatchSize))
		return;
	const uint2 pxCoord = dtid + dispatchOffset;

	const float2 uv = (pxCoord + 0.5) * RcpFrameDim;
	const uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(uv);
	const float blendWeight = GetCenterFullMaskWeight(uv, eyeIndex);

	const half baseAo = srcBaseAo[pxCoord];

	// Periphery path: no center contribution, so avoid center texture reads.
	if (blendWeight <= 0.0) {
		outAo[pxCoord] = baseAo;
		return;
	}

	const half centerAo = srcCenterAo[pxCoord];
	const bool fullCenter = (blendWeight >= 1.0);

	if (fullCenter) {
		outAo[pxCoord] = centerAo;
	} else {
		outAo[pxCoord] = lerp(baseAo, centerAo, blendWeight);
	}
}
