#ifndef TERRAIN_MATERIAL_SUBDIVISION_HLSLI
#define TERRAIN_MATERIAL_SUBDIVISION_HLSLI

// Textual sharing preserves the hull shader's precise expression order.
#define TERRAIN_MATERIAL_FACTOR(maximumFactor, pixelScale, errorTarget, materialActivity, patchSpacing, result)          \
	const float pixelsPerSegment = max(1.0f, 4.0f * errorTarget);                                                        \
	const float spacing = patchSpacing;                                                                                  \
	const float fine = clamp(spacing * min(maximumFactor / 128.0f, pixelScale / pixelsPerSegment), 1.0f, maximumFactor); \
	result = lerp(1.0f, fine, saturate(materialActivity * pixelScale / errorTarget));                                    \
	result = result >= maximumFactor ? maximumFactor : clamp(exp2(round(log2(result))), 1.0f, maximumFactor)

#ifdef __cplusplus
#	include <algorithm>
#	include <cmath>
namespace TerrainMaterialSubdivision
{
	using std::clamp;
	using std::exp2;
	using std::log2;
	using std::max;
	using std::min;
	inline float saturate(float value) { return clamp(value, 0.0f, 1.0f); }
	inline float lerp(float first, float second, float amount) { return first + amount * (second - first); }
	inline float round(float value) { return std::nearbyint(value); }
	inline float Factor(float maximum, float patchSpacing, float pixelsPerUnit, float errorPixels, float activity)
	{
		float factor = 1;
		TERRAIN_MATERIAL_FACTOR(maximum, pixelsPerUnit, errorPixels, activity, patchSpacing, factor);
		return factor;
	}
}
#endif

#endif
