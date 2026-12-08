#include "Common/GBuffer.hlsli"
#include "ScreenSpaceGI/common.hlsli"

Texture2D<float4> srcNormalRoughness : register(t0);

RWTexture2D<unorm float2> outNormal0 : register(u0);
#ifdef GI
RWTexture2D<unorm float2> outNormal1 : register(u1);
RWTexture2D<unorm float2> outNormal2 : register(u2);
RWTexture2D<unorm float2> outNormal3 : register(u3);
RWTexture2D<unorm float2> outNormal4 : register(u4);
#endif

float2 NormalMIPFilter(float2 enc0, float2 enc1, float2 enc2, float2 enc3)
{
	float3 avg = GBuffer::DecodeNormal(enc0) + GBuffer::DecodeNormal(enc1) + GBuffer::DecodeNormal(enc2) + GBuffer::DecodeNormal(enc3);
	// Octahedral encoding is scale invariant; opposing normals need a finite fallback.
	return dot(avg, avg) > 1e-8 ? GBuffer::EncodeNormal(avg) : enc0;
}

void GatherNormalQuad(int2 topLeft, int2 minCoord, int2 maxCoord,
	out float2 normal0, out float2 normal1, out float2 normal2, out float2 normal3)
{
	// Center the gather between texels, away from rounding-sensitive footprint boundaries.
	float2 uv = (clamp(topLeft, minCoord, maxCoord) + 1.0) * RcpTexDim;
	float4 nr0 = srcNormalRoughness.GatherRed(samplerPointClamp, uv);
	float4 nr1 = srcNormalRoughness.GatherGreen(samplerPointClamp, uv);
	normal0 = float2(nr0.w, nr1.w);
	normal1 = float2(nr0.z, nr1.z);
	normal2 = float2(nr0.x, nr1.x);
	normal3 = float2(nr0.y, nr1.y);
	if (topLeft.x < minCoord.x || topLeft.x >= maxCoord.x) {
		normal1 = normal0;
		normal3 = normal2;
	}
	if (topLeft.y < minCoord.y || topLeft.y >= maxCoord.y) {
		normal2 = normal0;
		normal3 = normal1;
	}
}

#if defined(HALF_RES) || defined(QUARTER_RES)
float2 GatherNormalMIP(uint2 workingPixel)
{
	workingPixel = min(workingPixel, max(uint2(OUT_FRAME_DIM), 1u) - 1);
	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord((workingPixel + .5) * RCP_OUT_FRAME_DIM);
	int2 minCoord = ClampFramePixelCoord(int2(0, 0), eyeIndex, FrameDim);
	int2 maxCoord = ClampFramePixelCoord(int2(FrameDim), eyeIndex, FrameDim);
	int2 topLeft = int2(workingPixel << RES_MIP) + (1 << (RES_MIP - 1)) - 1;
	float2 normal0, normal1, normal2, normal3;
	GatherNormalQuad(topLeft, minCoord, maxCoord, normal0, normal1, normal2, normal3);
	return NormalMIPFilter(normal0, normal1, normal2, normal3);
}
#endif

#ifdef GI
float2 FilterNormalMip(float2 normal0, float2 normal1, float2 normal2, float2 normal3, uint2 outputCoord, uint inputMip)
{
	float2 inputFrameDim = OUT_FRAME_DIM / (1u << inputMip);
	int2 topLeft = int2(outputCoord * 2);
	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord((topLeft + 1.0) * RCP_OUT_FRAME_DIM * (1u << inputMip));
	uint2 inputDim = uint2(ceil(inputFrameDim));
	int2 minCoord = ClampFramePixelCoord(int2(0, 0), eyeIndex, inputFrameDim, inputDim);
	int2 maxCoord = ClampFramePixelCoord(int2(inputDim), eyeIndex, inputFrameDim, inputDim);
	// A reduction crossing the eye split repeats its own eye's nearest child.
	if (topLeft.x < minCoord.x) {
		normal0 = normal1;
		normal2 = normal3;
	} else if (topLeft.x + 1 > maxCoord.x) {
		normal1 = normal0;
		normal3 = normal2;
	}
	if (topLeft.y + 1 > maxCoord.y) {
		normal2 = normal0;
		normal3 = normal1;
	}
	return NormalMIPFilter(normal0, normal1, normal2, normal3);
}

groupshared float2 g_scratchNormal[8][8];
#endif
[numthreads(8, 8, 1)] void main(uint2 dispatchThreadID : SV_DispatchThreadID, uint2 groupThreadID : SV_GroupThreadID) {
	// MIP 0
	const uint2 baseCoord = dispatchThreadID;
	const uint2 pixCoord = baseCoord * 2;
	const uint2 workingDim = uint2(OUT_FRAME_DIM);
#if defined(HALF_RES) || defined(QUARTER_RES)
	float2 normal0 = GatherNormalMIP(pixCoord + uint2(0, 0));
	float2 normal1 = GatherNormalMIP(pixCoord + uint2(1, 0));
	float2 normal2 = GatherNormalMIP(pixCoord + uint2(0, 1));
	float2 normal3 = GatherNormalMIP(pixCoord + uint2(1, 1));
#else
	float2 normal0, normal1, normal2, normal3;
	GatherNormalQuad(int2(pixCoord), int2(0, 0), int2(max(workingDim, 1u)) - 1, normal0, normal1, normal2, normal3);
#endif
	if (all(pixCoord < workingDim))
		outNormal0[pixCoord] = normal0;
	if (all(pixCoord + uint2(1, 0) < workingDim))
		outNormal0[pixCoord + uint2(1, 0)] = normal1;
	if (all(pixCoord + uint2(0, 1) < workingDim))
		outNormal0[pixCoord + uint2(0, 1)] = normal2;
	if (all(pixCoord + uint2(1, 1) < workingDim))
		outNormal0[pixCoord + uint2(1, 1)] = normal3;

#ifdef GI
	// MIP 1
	float2 nm1 = FilterNormalMip(normal0, normal1, normal2, normal3, baseCoord, 0);
#	if !defined(HALF_RES) && !defined(QUARTER_RES)
	// Point samples at fractional frame edges require initialized padding in coarse mips.
	if (all(baseCoord < max(uint2(TexDim) >> 1, 1u)))
		outNormal1[baseCoord] = nm1;
#	endif
	g_scratchNormal[groupThreadID.x][groupThreadID.y] = nm1;

	GroupMemoryBarrierWithGroupSync();

	// MIP 2
	[branch] if (all((groupThreadID.xy % 2) == 0))
	{
		float2 inTL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 0];
		float2 inTR = g_scratchNormal[groupThreadID.x + 1][groupThreadID.y + 0];
		float2 inBL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 1];
		float2 inBR = g_scratchNormal[groupThreadID.x + 1][groupThreadID.y + 1];

		float2 nm2 = FilterNormalMip(inTL, inTR, inBL, inBR, baseCoord / 2, 1);
#	if !defined(QUARTER_RES)
		if (all(baseCoord / 2 < max(uint2(TexDim) >> 2, 1u)))
			outNormal2[baseCoord / 2] = nm2;
#	endif
		g_scratchNormal[groupThreadID.x][groupThreadID.y] = nm2;
	}

	GroupMemoryBarrierWithGroupSync();

	// MIP 3
	[branch] if (all((groupThreadID.xy % 4) == 0))
	{
		float2 inTL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 0];
		float2 inTR = g_scratchNormal[groupThreadID.x + 2][groupThreadID.y + 0];
		float2 inBL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 2];
		float2 inBR = g_scratchNormal[groupThreadID.x + 2][groupThreadID.y + 2];

		float2 nm3 = FilterNormalMip(inTL, inTR, inBL, inBR, baseCoord / 4, 2);
		if (all(baseCoord / 4 < max(uint2(TexDim) >> 3, 1u)))
			outNormal3[baseCoord / 4] = nm3;
		g_scratchNormal[groupThreadID.x][groupThreadID.y] = nm3;
	}

	GroupMemoryBarrierWithGroupSync();

	// MIP 4
	[branch] if (all((groupThreadID.xy % 8) == 0))
	{
		float2 inTL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 0];
		float2 inTR = g_scratchNormal[groupThreadID.x + 4][groupThreadID.y + 0];
		float2 inBL = g_scratchNormal[groupThreadID.x + 0][groupThreadID.y + 4];
		float2 inBR = g_scratchNormal[groupThreadID.x + 4][groupThreadID.y + 4];

		float2 nm4 = FilterNormalMip(inTL, inTR, inBL, inBR, baseCoord / 8, 3);
		if (all(baseCoord / 8 < max(uint2(TexDim) >> 4, 1u)))
			outNormal4[baseCoord / 8] = nm4;
	}
#endif
}
