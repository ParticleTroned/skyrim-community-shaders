#ifndef __UPSCALING_VR_STENCIL_HLSLI__
#define __UPSCALING_VR_STENCIL_HLSLI__

namespace VRStencil
{
	// Visible surfaces also carry material flags, including water's 0x04 bit.
	static const uint HiddenArea = 0xFF;
}

#endif
