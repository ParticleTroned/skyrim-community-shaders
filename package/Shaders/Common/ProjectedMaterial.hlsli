#ifndef CSX_PROJECTED_MATERIAL_HLSLI
#define CSX_PROJECTED_MATERIAL_HLSLI

#ifndef CSX_UV_GRADIENTS_HLSLI
#	include "Common/UVGradients.hlsli"
#endif

namespace ProjectedMaterial
{
	/// Map a parallax UV hit back onto the receiver's local surface for coating projection.
	/// Gradients must come from the undisplaced UVs and camera-relative position before divergent flow.
	float3 GetParallaxPositionOffset(float2 uvOffset, float2 uvDx, float2 uvDy, float3 positionDx, float3 positionDy)
	{
		float3 result = 0.0;
		[branch] if (any(uvOffset != 0.0))
		{
			float2 screenOffset;
			if (UVGradients::TryGetScreenOffset(uvOffset, uvDx, uvDy, screenOffset)) {
				float3 positionOffset = positionDx * screenOffset.x + positionDy * screenOffset.y;
				result = all(isfinite(positionOffset)) ? positionOffset : 0.0;
			}
		}
		return result;
	}
}

#endif
