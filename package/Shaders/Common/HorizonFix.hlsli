#ifndef COMMON_HORIZON_FIX_HLSLI
#define COMMON_HORIZON_FIX_HLSLI

/** Depth thresholds in the standard convention, shared by water and its consumers. */
namespace HorizonFix
{
	// Eight depth quanta keep folded water ahead of clear depth in D24 and D32F.
	static const float FoldedDepth = 1.0 - 8.0 / 16777216.0;
	static const float EmptyDepthThreshold = 1.0 - 64.0 / 16777216.0;
	// Separate folded water from sky without treating the surface as a clear pixel.
	static const float SkyDepthThreshold = 1.0 - 4.0 / 16777216.0;
}

#endif
