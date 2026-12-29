#ifndef __UPSCALING_STEREO_DEPTH_HLSLI__
#define __UPSCALING_STEREO_DEPTH_HLSLI__

#include "Common/ReverseZ.hlsli"
#include "Common/VR.hlsli"

namespace UpscaleDepth
{
	// Integer viewport extents exclude unused resolution padding as well as the other eye.
	int4 EyeBounds(int2 size, float2 scale, uint eye)
	{
		int2 active = min(size, max(int2(float2(size) * scale), int2(2, 1)));
		return int4(Stereo::ClampToEyeBounds(0, eye, active), Stereo::ClampToEyeBounds(active - 1, eye, active));
	}

	float2 ClampUV(float2 uv, int2 size, int4 bounds)
	{
		return clamp(uv * size, bounds.xy + 0.5, bounds.zw + 0.5) / size;
	}

	int4 Footprint(float2 pixel, int4 bounds)
	{
		int2 origin = int2(floor(pixel - 0.5));
		return clamp(int4(origin, origin + 1), bounds.xyxy, bounds.zwzw);
	}

	float Nearest(Texture2D<float> depth, SamplerState depthSampler, float2 uv, int2 size, int4 bounds, float useWideKernel)
	{
		float2 pixel = uv * size;
		float nearest;
		[branch] if (useWideKernel > 0.5)
		{
			// Offset before clamping so a UV on the upper edge keeps the same footprint.
			int2 origin = int2(pixel);
			int2 center = clamp(origin, bounds.xy, bounds.zw);
			int2 lo = clamp(origin - 1, bounds.xy, bounds.zw);
			int2 hi = clamp(origin + 1, bounds.xy, bounds.zw);
			float corners = FrameBuffer::NearestDepth(float4(
				depth.Load(int3(lo, 0)), depth.Load(int3(hi.x, lo.y, 0)),
				depth.Load(int3(lo.x, hi.y, 0)), depth.Load(int3(hi, 0))));
			float edges = FrameBuffer::NearestDepth(float4(
				depth.Load(int3(center.x, lo.y, 0)), depth.Load(int3(center.x, hi.y, 0)),
				depth.Load(int3(lo.x, center.y, 0)), depth.Load(int3(hi.x, center.y, 0))));
			nearest = FrameBuffer::NearerDepth(FrameBuffer::NearerDepth(corners, edges), depth.Load(int3(center, 0)));
		}
		else
		{
			// Sampler clamping stops at the texture boundary, so use explicit taps at eye borders.
			[branch] if (all(pixel >= bounds.xy + 1.0) && all(pixel <= bounds.zw))
			{
				nearest = FrameBuffer::NearestDepth(depth.GatherRed(depthSampler, uv));
			}
			else
			{
				int4 taps = Footprint(pixel, bounds);
				nearest = FrameBuffer::NearestDepth(float4(
					depth.Load(int3(taps.xy, 0)), depth.Load(int3(taps.zy, 0)),
					depth.Load(int3(taps.xw, 0)), depth.Load(int3(taps.zw, 0))));
			}
		}
		return nearest;
	}
}

#endif
