#ifndef COMMON_FRUSTUM_HLSLI
#define COMMON_FRUSTUM_HLSLI

namespace Frustum
{
	void ExtractPlanes(row_major float4x4 projection, out float4 planes[6])
	{
		planes[0] = projection[3] + projection[0];
		planes[1] = projection[3] - projection[0];
		planes[2] = projection[3] + projection[1];
		planes[3] = projection[3] - projection[1];
		planes[4] = projection[2];
		planes[5] = projection[3] - projection[2];
	}

	// The support point bounds the whole box; uncertain arithmetic retains geometry.
	bool OutsideBoxPlane(float4 plane, float3 center, float3 extent)
	{
		float reach = dot(abs(plane.xyz), extent);
		float distance = dot(plane, float4(center, 1));
		float tolerance = 1e-5 * (1 + dot(abs(plane), float4(abs(center) + extent, 1)));
		return isfinite(distance) && isfinite(reach) && isfinite(tolerance) && distance + reach < -tolerance;
	}
}

#endif
