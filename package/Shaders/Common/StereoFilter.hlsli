#ifndef __STEREO_FILTER_HLSLI__
#define __STEREO_FILTER_HLSLI__

#include "Common/FrameBuffer.hlsli"
#include "Common/VRStereoEffects.hlsli"

namespace StereoFilter
{
	static const uint MaxTaps = 16;

	/** Compute the bilinear footprint limits from the output eye before applying tap offsets. */
	float4 SourceBounds(Texture2D<float4> source, float2 outputUV, uint eye, bool dynamicSource)
	{
		uint2 size;
		source.GetDimensions(size.x, size.y);
		if (!dynamicSource)
			return float4(Stereo::ClampToEyeUV(0.0, eye, size), Stereo::ClampToEyeUV(1.0, eye, size));

		float2 scale = FrameBuffer::DynamicResolutionParams1.xy;
		float2 lo = FrameBuffer::ClampDynamicResolutionAdjustedScreenPosition(0.0, outputUV);
		float2 hi = FrameBuffer::ClampDynamicResolutionAdjustedScreenPosition(1.0, outputUV);
		lo = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(lo, eye, size, scale);
		hi = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(hi, eye, size, scale);
		// Sampler clamping alone can still blend the last active row with padding.
		lo.y = 0.5 / size.y;
		hi.y = (max(1.0, floor(size.y * scale.y)) - 0.5) / size.y;
		return float4(lo, hi);
	}
}

#endif
