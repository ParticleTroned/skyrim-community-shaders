#ifndef SUBSURFACE_SCATTERING_VIEWPORT_HLSLI
#define SUBSURFACE_SCATTERING_VIEWPORT_HLSLI

#include "Common/VR.hlsli"

/** Selects the camera from the active packed viewport, not its allocation. */
uint SSSGetEyeIndex(uint2 pixel)
{
#ifdef VR
	return pixel.x >= (SSSActiveDim.x >> 1) ? 1 : 0;
#else
	return 0;
#endif
}

/** Inclusive texel bounds for one eye; callers clamp before integer conversion. */
void SSSGetSampleBounds(uint eyeIndex, out float2 minPixel, out float2 maxPixel)
{
#ifdef VR
	minPixel = Stereo::ClampToEyeBounds(int2(0, 0), eyeIndex, SSSActiveDim);
	maxPixel = Stereo::ClampToEyeBounds(int2(SSSActiveDim) - 1, eyeIndex, SSSActiveDim);
#else
	minPixel = 0.0;
	maxPixel = float2(SSSActiveDim) - 1.0;
#endif
}

#endif
