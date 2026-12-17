#ifndef TERRAIN_PATCH_CULLING_INCLUDED
#define TERRAIN_PATCH_CULLING_INCLUDED

#include "Common/Frustum.hlsli"

Texture2D<float2> TerrainPatchBounds : register(t2);

bool TerrainOutsideView(float3 center, float3 extent, uint eye)
{
	precise float4x4 projection = TerrainCullProjection(eye);
	if (!all(isfinite(projection[0])) || !all(isfinite(projection[1])) || !all(isfinite(projection[2])) || !all(isfinite(projection[3])))
		return false;
#ifdef VR
	if ((StereoEnabled != 0 && StereoEnabled != 1) || !all(isfinite(EyeOffsetScale)) || !all(isfinite(EyeClipEdge[eye])))
		return false;
	// Match the native packed viewport and its eye clip plane, including mono passes.
	float4 eyePlane = mul(EyeClipEdge[eye], projection);
	eyePlane.w += abs(EyeClipEdge[eye].z) * TerrainEyePosition.w;
#	if defined(RENDER_SHADOWMAP_CLAMPED)
	float4 clampedEyePlane = mul(float4(EyeClipEdge[eye].xy, 0, EyeClipEdge[eye].w), projection);
	clampedEyePlane.w += abs(EyeClipEdge[eye].z) * TerrainEyePosition.w;
#	endif
	float offset = StereoEnabled != 0 ? EyeOffsetScale[eye] : 0;
	projection[0] = (2.0 - StereoEnabled) * 0.5 * projection[0] + offset * projection[3];
#endif
	float4 planes[6];
	Frustum::ExtractPlanes(projection, planes);
	bool outside = false;
	[unroll] for (uint plane = 0; plane < 4; ++plane)
		outside = outside || Frustum::OutsideBoxPlane(planes[plane], center, extent);
#if TERRAIN_CULLING_MODE == 2
	[branch] if (TerrainWorldOrigin.w >= 4)
	{
		// Offset-depth shares the hull stage; bound either sign of its clip-space offset.
		planes[4].w += TerrainEyePosition.w;
		planes[5].w += TerrainEyePosition.w;
#	if !defined(RENDER_SHADOWMAP_CLAMPED)
		outside = outside || Frustum::OutsideBoxPlane(planes[4], center, extent);
#	endif
		outside = outside || Frustum::OutsideBoxPlane(planes[5], center, extent);
	}
#endif
#ifdef VR
	if (StereoEnabled != 0) {
		bool eyeOutside = Frustum::OutsideBoxPlane(eyePlane, center, extent);
#	if defined(RENDER_SHADOWMAP_CLAMPED)
		// Clamping depth is piecewise affine; both pieces must reject the box.
		[branch] if (eyeOutside && EyeClipEdge[eye].z != 0)
			eyeOutside = Frustum::OutsideBoxPlane(clampedEyePlane, center, extent);
#	endif
		outside = outside || eyeOutside;
	}
#endif
	return outside;
}

bool TerrainPatchOutside(InputPatch<TerrainControlPoint, 4> patch)
{
	if (TerrainWorldOrigin.w == 0)
		return false;
	float2 lo = min(patch[0].Position.xy, patch[3].Position.xy);
	float2 hi = max(patch[0].Position.xy, patch[3].Position.xy);
	int2 cell = (int2)round((lo + 2048.0) / 128.0);
	float2 heights = TerrainPatchBounds.Load(int3(cell, 0));
	if (!all(isfinite(lo)) || !all(isfinite(hi)) || !all(isfinite(heights)) || heights.x >= heights.y)
		return false;
	float3 center = float3((lo + hi) * 0.5, (heights.x + heights.y) * 0.5);
	float3 extent = float3((hi - lo) * 0.5 + 1.0, (heights.y - heights.x) * 0.5);
#if defined(VR) && TERRAIN_CULLING_MODE == 2
	if (StereoEnabled == 1 && (patch[0].InstanceID & 1) != 0)
		return TerrainOutsideView(center, extent, 1);
	return TerrainOutsideView(center, extent, 0);
#else
	bool outside = TerrainOutsideView(center, extent, 0);
#	ifdef VR
	// A visible first eye retains both instances without evaluating the second view.
	[branch] if (outside && StereoEnabled != 0) return TerrainOutsideView(center, extent, 1);
#	endif
	return outside;
#endif
}

#endif
