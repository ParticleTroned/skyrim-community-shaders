#include "Common/ReverseZ.hlsli"
#include "Common/SharedData.hlsli"
#include "Upscaling/EncodeTexturesBounds.hlsli"

cbuffer UpscalingData : register(b0)
{
	float2 DispatchDim;
	float2 TrueSamplingDim;  // BufferDim.xy * ResolutionScale
	float2 InvTrueSamplingDim;
	float SeamCenterX;
	float SeamHalfWidthPx;
	float MaskDepthThreshold;
	float VRSeamHardening;
	float2 SourceOffset;
	float2 OutputOffset;
	float2 SourceSamplingXBounds;  // Full-eye bounds, not the foveated dispatch crop
};

Texture2D<float2> TAAMask : register(t0);
Texture2D<float4> NormalsWaterMask : register(t1);
Texture2D<float2> MotionVectorMask : register(t2);
Texture2D<float> DepthMask : register(t3);

RWTexture2D<float> ReactiveMask : register(u0);
RWTexture2D<float> TransparencyCompositionMask : register(u1);
RWTexture2D<float2> MotionVectorOutput : register(u2);
#if defined(DEPTH_OUTPUT)
RWTexture2D<float> DepthOutput : register(u3);
#endif

#if defined(DLSS)
static const uint kEncodeDepthTileDim = 12;
groupshared float DepthTile[kEncodeDepthTileDim * kEncodeDepthTileDim];
groupshared float2 MotionTile[kEncodeDepthTileDim * kEncodeDepthTileDim];
#endif

float IsMaskedDepth(float depth)
{
	return (DepthOrder::Reversed ? depth >= 1.0 - MaskDepthThreshold : depth <= MaskDepthThreshold) ? 1.0 : 0.0;
}

float ComputeMaskEdgeFactor(uint2 sourcePos
#if defined(DLSS)
	,
	uint2 tileCenter
#endif
)
{
	static const int2 offsets[4] = {
		int2(1, 0),
		int2(-1, 0),
		int2(0, 1),
		int2(0, -1)
	};

#if defined(DLSS)
	float centerMasked = IsMaskedDepth(DepthTile[tileCenter.y * kEncodeDepthTileDim + tileCenter.x]);
#else
	float centerMasked = IsMaskedDepth(DepthMask[sourcePos]);
#endif
	float edge = 0.0;

	[unroll] for (uint i = 0; i < 4; ++i)
	{
		int2 samplePos = int2(sourcePos) + offsets[i];
		if (!IsEncodeTextureSourceSampleInBounds(samplePos, int2(TrueSamplingDim), SourceSamplingXBounds))
			continue;

#if defined(DLSS)
		const uint2 tilePos = uint2(int2(tileCenter) + offsets[i]);
		float neighborMasked = IsMaskedDepth(DepthTile[tilePos.y * kEncodeDepthTileDim + tilePos.x]);
#else
		float neighborMasked = IsMaskedDepth(DepthMask[samplePos]);
#endif
		edge = max(edge, abs(neighborMasked - centerMasked));
	}

	return edge;
}

float ComputeSeamFactor(uint2 sourcePos)
{
	float seamHalfWidth = max(SeamHalfWidthPx, 0.0001);
	float seamCenterUv = SeamCenterX * InvTrueSamplingDim.x;
	float pixelUv = (float(sourcePos.x) + 0.5) * InvTrueSamplingDim.x;
	float seamDistance = abs(pixelUv - seamCenterUv) * TrueSamplingDim.x;
	return saturate((seamHalfWidth - seamDistance) / seamHalfWidth);
}

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID
#if defined(DLSS)
	,
	uint3 groupThreadID : SV_GroupThreadID
#endif
) {
#if defined(DLSS)
	const int2 tileOrigin = int2(dispatchID.xy - groupThreadID.xy) + int2(SourceOffset + 0.5) - 2;
	const uint lane = groupThreadID.y * 8 + groupThreadID.x;
	[unroll] for (uint index = lane; index < kEncodeDepthTileDim * kEncodeDepthTileDim; index += 8 * 8)
	{
		const int2 samplePos = tileOrigin + int2(index % kEncodeDepthTileDim, index / kEncodeDepthTileDim);
		float sampleDepth = 0.0;
		float2 sampleMotion = 0.0;
		if (IsEncodeTextureSourceSampleInBounds(samplePos, int2(TrueSamplingDim), SourceSamplingXBounds)) {
			sampleDepth = DepthMask[samplePos];
			sampleMotion = MotionVectorMask[samplePos];
		}
		DepthTile[index] = sampleDepth;
		MotionTile[index] = sampleMotion;
	}
	// Partial groups must populate the full-eye halo before inactive output lanes leave.
	GroupMemoryBarrierWithGroupSync();
#endif
	uint2 localPos = dispatchID.xy;
	if (any(localPos >= uint2(DispatchDim)))
		return;

	uint2 sourceOffset = uint2(SourceOffset + 0.5);
	uint2 sourcePos = localPos + sourceOffset;
	uint2 outputOffset = uint2(OutputOffset + 0.5);
	uint2 outputPos = localPos + outputOffset;
#if defined(DLSS)
	const uint2 tileCenter = groupThreadID.xy + 2;
	float depth = DepthTile[tileCenter.y * kEncodeDepthTileDim + tileCenter.x];
#else
	float depth = DepthMask[sourcePos];
#endif

	float2 taaMask = TAAMask[sourcePos];
	float transparencyCompositionMask = NormalsWaterMask[sourcePos].z;
	float reactiveMask = taaMask.x * 0.1 + taaMask.y;

#if defined(DLSS)
	float2 motionVector = MotionTile[tileCenter.y * kEncodeDepthTileDim + tileCenter.x];
#elif defined(FSR)
	float2 motionVector = MotionVectorMask[sourcePos];
#endif
#if defined(DLSS) || defined(FSR)
	float2 outputMotionVector = motionVector;
#endif

#if defined(DLSS)
	float nearFactor = smoothstep(4096.0 * 2.5, 0.0, SharedData::GetScreenDepth(depth));

	// Find longest motion vector in 5x5 neighborhood
	float2 longestMotionVector = motionVector;
	float maxMotionLengthSq = dot(motionVector, motionVector);

	[unroll] for (int y = -2; y <= 2; y++)
	{
		[unroll] for (int x = -2; x <= 2; x++)
		{
			int2 samplePos = int2(sourcePos) + int2(x, y);

			// Never source temporal data from outside this eye in packed-stereo VR.
			if (!IsEncodeTextureSourceSampleInBounds(samplePos, int2(TrueSamplingDim), SourceSamplingXBounds))
				continue;

			const uint2 tilePos = uint2(int2(tileCenter) + int2(x, y));
			float neighborDepth = DepthTile[tilePos.y * kEncodeDepthTileDim + tilePos.x];

			// Take neighbor if it's longer AND closer
			if (FrameBuffer::IsNearerDepth(neighborDepth, depth)) {
				float2 neighborMotionVector = MotionTile[tilePos.y * kEncodeDepthTileDim + tilePos.x];

				// Square motion vector for length
				float motionLengthSq = dot(neighborMotionVector, neighborMotionVector);

				if (motionLengthSq > maxMotionLengthSq) {
					maxMotionLengthSq = motionLengthSq;
					longestMotionVector = neighborMotionVector;
				}
			}
		}
	}

	outputMotionVector = lerp(longestMotionVector, motionVector, nearFactor);
#endif

	if (VRSeamHardening > 0.5) {
		float seamFactor = ComputeSeamFactor(sourcePos);
		float maskEdgeFactor = ComputeMaskEdgeFactor(sourcePos
#if defined(DLSS)
			,
			tileCenter
#endif
		);

#if defined(DLSS) || defined(FSR)
		// Reduce temporal reprojection confidence near eye seam and HMD mask edges.
		float seamScale = lerp(1.0, 0.25, seamFactor);
		float maskScale = lerp(1.0, 0.0, maskEdgeFactor);
		outputMotionVector *= min(seamScale, maskScale);
#endif

		float hardeningMask = max(seamFactor * 0.6, maskEdgeFactor);
		reactiveMask = max(reactiveMask, hardeningMask);
		transparencyCompositionMask = max(transparencyCompositionMask, hardeningMask);
	}

#if defined(DLSS) || defined(FSR)
	MotionVectorOutput[outputPos] = outputMotionVector;
#endif

#if defined(DEPTH_OUTPUT)
	DepthOutput[outputPos] = depth;
#endif

	ReactiveMask[outputPos] = reactiveMask;

	TransparencyCompositionMask[outputPos] = transparencyCompositionMask;
}
