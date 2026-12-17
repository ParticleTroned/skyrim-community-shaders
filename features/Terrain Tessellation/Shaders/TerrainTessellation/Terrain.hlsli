#ifndef TERRAIN_TESSELLATION_INCLUDED
#define TERRAIN_TESSELLATION_INCLUDED

// Rise-limited cubic interpolation is adapted from hakasapl/SmoothTerrain.
Texture2D<float4> TerrainHeights : register(t0);

cbuffer TerrainParameters : register(b3)
{
	float4 TerrainWorldOrigin;
	float4 TerrainPlayerRange;
	float4 TerrainPreviousPlayerRange;
	float4 TerrainQuality;
	float4 TerrainSurface;
	float4 TerrainPreviousSurface;
	float4 TerrainQuadBounds;
	float4 TerrainEyePosition;
	float4 TerrainShape;
	float4 TerrainPreviousShape;
	float4 TerrainMaterial;
	float4 TerrainPreviousMaterial;
	float4 TerrainMaterialBlend;  // w selects current-surface edge detail for shared cells.
	float4 TerrainPreviousQuadBounds;
};

#if defined(TERRAIN_DECAL_FOOTPRINTS) || defined(TERRAIN_DECAL_FOLLOW)
#	include "TerrainTessellation/DecalSurface.hlsli"
#endif

struct TerrainControlPoint
{
	float4 Position: POSITION0;
	float2 TexCoord: TEXCOORD0;
	float4 Normal: NORMAL0;
	float4 Bitangent: BINORMAL0;
	float4 Color: COLOR0;
	float4 Weights1: TEXCOORD2;
	float4 Weights2: TEXCOORD3;
	uint InstanceID: TEXCOORD4;
};

struct TerrainFactors
{
	float Edge[4] : SV_TessFactor;
	float Inside[2] : SV_InsideTessFactor;
#ifdef TERRAIN_REUSE_PATCH_SURFACE
	float2 SurfaceCell: TEXCOORD8;
	float4 SurfaceRows[4] : TEXCOORD9;
	float4 PreviousSurfaceRows[4] : TEXCOORD13;
#endif
};

float4 TerrainNativeWeights(float2 uv)
{
	return uv.x + uv.y <= 1.0 ? float4(1.0 - uv.x - uv.y, uv.x, uv.y, 0.0) :
	                            float4(0.0, 1.0 - uv.y, 1.0 - uv.x, uv.x + uv.y - 1.0);
}

float TerrainDetailFactor(float factor, float materialFactor)
{
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	return max(max(TerrainSurface.x, TerrainPreviousSurface.x) > 0.0 ? factor : 1.0, materialFactor);
#else
	return factor;
#endif
}

float4 TerrainGrid(int2 samplePosition)
{
	// The immutable 35-square upload includes the mirrored one-cell apron.
	return TerrainHeights.Load(int3(samplePosition + 1, 0));
}

float4 TerrainHeightWeights(float4 shape)
{
	const float radius = shape.y;
	float4 weights;
	if (radius <= 128.0)
		weights = float4(1.0 - radius / 128.0, radius / 128.0, 0.0, 0.0);
	else if (radius <= 256.0)
		weights = float4(0.0, 2.0 - radius / 128.0, radius / 128.0 - 1.0, 0.0);
	else
		weights = float4(0.0, 0.0, 2.0 - radius / 256.0, radius / 256.0 - 1.0);
	return lerp(float4(1.0, 0.0, 0.0, 0.0), weights, shape.z);
}

bool TerrainSameShape()
{
	return TerrainSurface.y == TerrainPreviousSurface.y && all(TerrainShape.xyz == TerrainPreviousShape.xyz);
}

bool TerrainBroadSmoothing(float4 shape)
{
	return shape.y > 0.0 && shape.z > 0.0;
}

float TerrainTangent(float previous, float knot, float next, float rise, float curvature)
{
	const float slack = rise * (27.0 / 8.0);
	return clamp((next - previous) * 0.5 * curvature, 3.0 * min(0.0, knot - previous) - slack,
		3.0 * max(0.0, next - knot) + slack);
}

float TerrainCurve(float4 heights, float t, float rise, float curvature)
{
	const float t2 = t * t;
	const float t3 = t2 * t;
	return heights.y * (2.0 * t3 - 3.0 * t2 + 1.0) +
	       TerrainTangent(heights.x, heights.y, heights.z, rise, curvature) * (t3 - 2.0 * t2 + t) +
	       heights.z * (3.0 * t2 - 2.0 * t3) +
	       TerrainTangent(heights.y, heights.z, heights.w, rise, curvature) * (t3 - t2);
}

void TerrainLoadSamples(int2 cell, int2 columns, int2 rows, out float4 samples[4], out float4 previousSamples[4])
{
	[branch] if (!TerrainBroadSmoothing(TerrainShape) && !TerrainBroadSmoothing(TerrainPreviousShape))
	{
		[unroll] for (int row = 0; row < 4; ++row)
		{
			[unroll] for (int column = 0; column < 4; ++column)
			{
				const float height = TerrainGrid(cell + (column - 1) * columns + (row - 1) * rows).x;
				samples[row][column] = height;
				previousSamples[row][column] = height;
			}
		}
		return;
	}
	const float4 weights = TerrainHeightWeights(TerrainShape);
	const float4 previousWeights = TerrainHeightWeights(TerrainPreviousShape);
	const bool sameHeights = all(TerrainShape.yz == TerrainPreviousShape.yz);
	[unroll] for (int row = 0; row < 4; ++row)
	{
		[unroll] for (int column = 0; column < 4; ++column)
		{
			const float4 levels = TerrainGrid(cell + (column - 1) * columns + (row - 1) * rows);
			samples[row][column] = dot(levels, weights);
			previousSamples[row][column] = samples[row][column];
			[branch] if (!sameHeights)
				previousSamples[row][column] = dot(levels, previousWeights);
		}
	}
}

void TerrainLoadSamples(int2 cell, out float4 samples[4], out float4 previousSamples[4])
{
	TerrainLoadSamples(cell, int2(1, 0), int2(0, 1), samples, previousSamples);
}

float TerrainEvaluateSurface(float4 samples[4], float2 fraction, float rise, float curvature)
{
	float4 rows;
	[unroll] for (int row = 0; row < 4; ++row)
		rows[row] = TerrainCurve(samples[row], fraction.x, rise * 0.5, curvature);
	return TerrainCurve(rows, fraction.y, rise * 0.5, curvature);
}

float TerrainCurveSlope(float4 heights, float t, float rise, float curvature)
{
	const float t2 = t * t;
	return heights.y * (6.0 * t2 - 6.0 * t) +
	       TerrainTangent(heights.x, heights.y, heights.z, rise, curvature) * (3.0 * t2 - 4.0 * t + 1.0) +
	       heights.z * (6.0 * t - 6.0 * t2) +
	       TerrainTangent(heights.y, heights.z, heights.w, rise, curvature) * (3.0 * t2 - 2.0 * t);
}

float2 TerrainTangentDerivative(float2 previous, float2 knot, float2 next, float rise, float curvature)
{
	// Each pair carries a value and its derivative through the active limiter branch.
	const float slack = rise * (27.0 / 8.0);
	const float2 lower = (knot.x < previous.x ? 3.0 * (knot - previous) : 0.0.xx) - float2(slack, 0.0);
	const float2 upper = (next.x > knot.x ? 3.0 * (next - knot) : 0.0.xx) + float2(slack, 0.0);
	const float2 tangent = (next - previous) * 0.5 * curvature;
	return tangent.x < lower.x ? lower : (tangent.x > upper.x ? upper : tangent);
}

float2 TerrainSurfaceGradient(float4 samples[4], float2 fraction, float rise, float curvature)
{
	float4 rows, derivatives;
	[unroll] for (int row = 0; row < 4; ++row)
	{
		rows[row] = TerrainCurve(samples[row], fraction.x, rise * 0.5, curvature);
		derivatives[row] = TerrainCurveSlope(samples[row], fraction.x, rise * 0.5, curvature);
	}
	const float t = fraction.y, t2 = t * t, t3 = t2 * t;
	const float first = TerrainTangentDerivative(float2(rows.x, derivatives.x), float2(rows.y, derivatives.y),
		float2(rows.z, derivatives.z), rise * 0.5, curvature)
	                        .y;
	const float second = TerrainTangentDerivative(float2(rows.y, derivatives.y), float2(rows.z, derivatives.z),
		float2(rows.w, derivatives.w), rise * 0.5, curvature)
	                         .y;
	const float dx = derivatives.y * (2.0 * t3 - 3.0 * t2 + 1.0) + first * (t3 - 2.0 * t2 + t) +
	                 derivatives.z * (3.0 * t2 - 2.0 * t3) + second * (t3 - t2);
	return float2(dx, TerrainCurveSlope(rows, t, rise * 0.5, curvature)) / 128.0;
}

#ifdef TERRAIN_REUSE_PATCH_SURFACE
#	include "TerrainTessellation/PatchSurface.hlsli"
#endif

float TerrainInfluence(float2 modelXY, float4 playerRange, float4 surface, bool previous = false)
{
	// Prepared cells share bounds; unprepared neighbours retain exact native borders.
	const float4 bounds = previous ? TerrainPreviousQuadBounds : TerrainQuadBounds;
	const float2 border = min(modelXY - bounds.xy, bounds.zw - modelXY);
	const float boundary = smoothstep(0.0, 128.0, min(border.x, border.y));
	float range = 1.0;
	if (playerRange.w > 0.0) {
		const float distance = length(modelXY + TerrainWorldOrigin.xy - playerRange.xy);
		const float fade = max(1.0, playerRange.w * surface.z);
		range = smoothstep(0.0, fade, playerRange.w - distance);
	}
	float influence = boundary * range * surface.x;
#ifdef TERRAIN_DECAL_FOOTPRINTS
	influence *= TerrainFootprintMask(modelXY + TerrainWorldOrigin.xy, previous).z;
#endif
	return influence;
}

float2 TerrainInfluenceGradient(float2 modelXY, float4 playerRange, float4 surface)
{
	const float4 borders = float4(modelXY - TerrainQuadBounds.xy, TerrainQuadBounds.zw - modelXY);
	float distance = borders.x;
	float2 direction = float2(1.0, 0.0);
	if (borders.y < distance) {
		distance = borders.y;
		direction = float2(0.0, 1.0);
	}
	if (borders.z < distance) {
		distance = borders.z;
		direction = float2(-1.0, 0.0);
	}
	if (borders.w < distance) {
		distance = borders.w;
		direction = float2(0.0, -1.0);
	}
	const float t = saturate(distance / 128.0);
	const float boundary = t * t * (3.0 - 2.0 * t);
	const float2 boundaryGradient = direction * (6.0 * t * (1.0 - t) / 128.0);
	float range = 1.0;
	float2 rangeGradient = 0.0.xx;
	if (playerRange.w > 0.0) {
		const float2 delta = modelXY + TerrainWorldOrigin.xy - playerRange.xy;
		const float radius = length(delta);
		const float fade = max(1.0, playerRange.w * surface.z);
		const float r = saturate((playerRange.w - radius) / fade);
		range = r * r * (3.0 - 2.0 * r);
		rangeGradient = -delta / max(radius, 0.0001) * (6.0 * r * (1.0 - r) / fade);
	}
	float2 gradient = surface.x * (range * boundaryGradient + boundary * rangeGradient);
#ifdef TERRAIN_DECAL_FOOTPRINTS
	const float3 mask = TerrainFootprintMask(modelXY + TerrainWorldOrigin.xy, false);
	gradient = gradient * mask.z + surface.x * boundary * range * mask.xy;
#endif
	return gradient;
}

float TerrainDesiredFactor(float error, float3 modelPosition)
{
	const float distance = max(32.0, length(modelPosition + TerrainWorldOrigin.xyz - TerrainEyePosition.xyz));
	const float pixels = error * max(TerrainSurface.w, TerrainPreviousSurface.w) / distance;
	const float desired = sqrt(max(1.0, pixels / max(0.125, TerrainQuality.z)));
	return min(TerrainQuality.y, exp2(ceil(log2(desired))));
}

bool TerrainRangeIntersects(float2 minimum, float2 maximum, float4 playerRange, float4 surface)
{
	if (surface.x <= 0.0)
		return false;
	if (playerRange.w <= 0.0)
		return true;
	const float2 localPlayer = playerRange.xy - TerrainWorldOrigin.xy;
	const float2 nearest = clamp(localPlayer, minimum, maximum);
	const float2 delta = localPlayer - nearest;
	return dot(delta, delta) < playerRange.w * playerRange.w;
}

bool TerrainRangeIntersects(float2 minimum, float2 maximum)
{
	// Mixed factors can cross the native diagonal; wholly native patches keep factor one.
	float4 surface = TerrainSurface;
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	surface.x = 1;
#endif
	return TerrainRangeIntersects(minimum, maximum, TerrainPlayerRange, surface);
}

float TerrainDeviation(float3 nativePosition, float2 fraction, float4 samples[4], float4 previousSamples[4],
	float linearHeight, float previousLinearHeight)
{
	const float currentInfluence = TerrainInfluence(nativePosition.xy, TerrainPlayerRange, TerrainSurface);
	const float previousInfluence = TerrainInfluence(nativePosition.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true);
	if (max(currentInfluence, previousInfluence) <= 0.0)
		return max(TerrainBroadSmoothing(TerrainShape) ? abs(nativePosition.z - linearHeight) : 0.0,
			TerrainBroadSmoothing(TerrainPreviousShape) ? abs(nativePosition.z - previousLinearHeight) : 0.0);
	const float currentHeight = TerrainEvaluateSurface(samples, fraction, TerrainSurface.y, TerrainShape.x);
	const float previousHeight = previousInfluence <= 0.0 || TerrainSameShape() ? currentHeight :
	                                                                              TerrainEvaluateSurface(previousSamples, fraction, TerrainPreviousSurface.y, TerrainPreviousShape.x);
	const float currentError = TerrainBroadSmoothing(TerrainShape) ? abs(lerp(nativePosition.z, currentHeight, currentInfluence) - linearHeight) :
	                                                                 abs(currentHeight - nativePosition.z) * currentInfluence;
	const float previousError = TerrainBroadSmoothing(TerrainPreviousShape) ? abs(lerp(nativePosition.z, previousHeight, previousInfluence) - previousLinearHeight) :
	                                                                          abs(previousHeight - nativePosition.z) * previousInfluence;
	return max(currentError, previousError);
}

#ifdef TERRAIN_MATERIAL_DISPLACEMENT
#	include "TerrainTessellation/MaterialDisplacement.hlsli"
#	include "TerrainTessellation/MaterialDetail.hlsli"
#endif

float TerrainEdgeFactor(float3 first, float3 second, float materialPotential)
{
	// A canonical edge order makes adjacent patches perform identical arithmetic.
	if (first.x > second.x || (first.x == second.x && first.y > second.y)) {
		const float3 temporary = first;
		first = second;
		second = temporary;
	}
	const float3 midpoint = (first + second) * 0.5;
	const float2 border = min(midpoint.xy - TerrainQuadBounds.xy, TerrainQuadBounds.zw - midpoint.xy);
	if (min(border.x, border.y) <= 0.0 || !TerrainRangeIntersects(first.xy, second.xy))
		return 1.0;
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	const float materialFactor = TerrainMaterialDetail(first, second, materialPotential);
	if (TerrainQuality.w != 0.0 && (materialFactor >= TerrainQuality.y || max(TerrainSurface.x, TerrainPreviousSurface.x) == 0))
		return materialFactor;
#else
	const float materialFactor = 1.0;
#endif
	if (TerrainQuality.w == 0.0)
		return TerrainDetailFactor(TerrainQuality.x, materialFactor);

	const int2 start = (int2)round((first.xy + 2048.0) / 128.0);
	const int2 direction = (int2)round((second.xy - first.xy) / 128.0);
	float4 samples[4], previousSamples[4];
	TerrainLoadSamples(start, direction, int2(0, 0), samples, previousSamples);
	const float4 heights = samples[0], previousHeights = previousSamples[0];
	// Siblings may have different visibility histories; shared edge factors must not.
	const bool edgeHistory = TerrainMaterialBlend.w == 0.0;
	float2 endpoints = float2(first.z, second.z), previousEndpoints = endpoints;
	[branch] if (TerrainBroadSmoothing(TerrainShape))
		endpoints = lerp(endpoints, heights.yz, float2(TerrainInfluence(first.xy, TerrainPlayerRange, TerrainSurface), TerrainInfluence(second.xy, TerrainPlayerRange, TerrainSurface)));
	[branch] if (edgeHistory && TerrainBroadSmoothing(TerrainPreviousShape))
		previousEndpoints = lerp(previousEndpoints, previousHeights.yz, float2(TerrainInfluence(first.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true), TerrainInfluence(second.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true)));
	float error = 0.0;
	[unroll] for (int sampleIndex = 1; sampleIndex <= 3; ++sampleIndex)
	{
		const float t = sampleIndex * 0.25;
		const float3 samplePosition = lerp(first, second, t);
		const float height = TerrainCurve(heights, t, TerrainSurface.y * 0.5, TerrainShape.x);
		const float influence = TerrainInfluence(samplePosition.xy, TerrainPlayerRange, TerrainSurface);
		const float currentError = TerrainBroadSmoothing(TerrainShape) ? abs(lerp(samplePosition.z, height, influence) - lerp(endpoints.x, endpoints.y, t)) :
		                                                                 abs(height - samplePosition.z) * influence;
		float previousError = 0.0;
		[branch] if (edgeHistory)
		{
			const float previousInfluence = TerrainInfluence(samplePosition.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true);
			const float previousHeight = previousInfluence <= 0.0 || TerrainSameShape() ? height : TerrainCurve(previousHeights, t, TerrainPreviousSurface.y * 0.5, TerrainPreviousShape.x);
			previousError = TerrainBroadSmoothing(TerrainPreviousShape) ? abs(lerp(samplePosition.z, previousHeight, previousInfluence) - lerp(previousEndpoints.x, previousEndpoints.y, t)) :
			                                                              abs(previousHeight - samplePosition.z) * previousInfluence;
		}
		error = max(error, max(currentError, previousError));
	}
	return TerrainDetailFactor(TerrainDesiredFactor(error, midpoint), materialFactor);
}

float3 TerrainEdgePosition(float3 first, float3 second, float parameter)
{
	if (first.x > second.x || (first.x == second.x && first.y > second.y)) {
		const float3 temporary = first;
		first = second;
		second = temporary;
		parameter = 1.0 - parameter;
	}
	if (parameter == 0.0)
		return first;
	if (parameter == 1.0)
		return second;
	precise float3 position = first + (second - first) * parameter;
	return position;
}

float TerrainInteriorFactor(InputPatch<TerrainControlPoint, 4> patch)
{
	const float2 minimum = min(patch[0].Position.xy, patch[3].Position.xy);
	float4 samples[4], previousSamples[4];
	TerrainLoadSamples((int2)round((minimum + 2048.0) / 128.0), samples, previousSamples);
	float4 corners = float4(patch[0].Position.z, patch[1].Position.z, patch[2].Position.z, patch[3].Position.z);
	float4 previousCorners = corners;
	[branch] if (TerrainBroadSmoothing(TerrainShape) || TerrainBroadSmoothing(TerrainPreviousShape))
	{
		[unroll] for (uint corner = 0; corner < 4; ++corner)
		{
			const float3 position = patch[corner].Position.xyz;
			const uint2 grid = (uint2)round((position.xy - minimum) / 128.0);
			const float knot = grid.y == 0 ? (grid.x == 0 ? samples[1].y : samples[1].z) : (grid.x == 0 ? samples[2].y : samples[2].z);
			const float previousKnot = grid.y == 0 ? (grid.x == 0 ? previousSamples[1].y : previousSamples[1].z) : (grid.x == 0 ? previousSamples[2].y : previousSamples[2].z);
			[branch] if (TerrainBroadSmoothing(TerrainShape))
				corners[corner] = lerp(position.z, knot, TerrainInfluence(position.xy, TerrainPlayerRange, TerrainSurface));
			[branch] if (TerrainBroadSmoothing(TerrainPreviousShape))
				previousCorners[corner] = lerp(position.z, previousKnot, TerrainInfluence(position.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true));
		}
	}
	float error = 0.0;
	// Off-center probes detect lobes that vanish at every boundary and the center.
	[unroll] for (uint probe = 0; probe < 5; ++probe)
	{
		const float2 uv = probe == 4 ? 0.5.xx : float2((probe & 1) ? 0.75 : 0.25, (probe & 2) ? 0.75 : 0.25);
		const float4 weights = TerrainNativeWeights(uv);
		const float3 position = patch[0].Position.xyz * weights.x + patch[1].Position.xyz * weights.y +
		                        patch[2].Position.xyz * weights.z + patch[3].Position.xyz * weights.w;
		error = max(error, TerrainDeviation(position, (position.xy - minimum) / 128.0, samples, previousSamples,
							   dot(corners, weights), dot(previousCorners, weights)));
	}
	return TerrainDesiredFactor(error, (patch[1].Position.xyz + patch[2].Position.xyz) * 0.5);
}

#ifdef TERRAIN_PATCH_CULLING
#	include "TerrainTessellation/PatchCulling.hlsli"
#endif

TerrainFactors TerrainPatchConstants(InputPatch<TerrainControlPoint, 4> patch)
{
	TerrainFactors result = (TerrainFactors)0;
#ifdef TERRAIN_PATCH_CULLING
	[branch] if (TerrainPatchOutside(patch)) return result;
#endif
	float4 materialPotential = 0;
	float materialFactor = 1.0;
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	[branch] if (TerrainRangeIntersects(min(patch[0].Position.xy, patch[3].Position.xy), max(patch[0].Position.xy, patch[3].Position.xy)))
	{
		[unroll] for (uint corner = 0; corner < 4; ++corner)
			materialPotential[corner] = TerrainMaterialPotential(patch[corner].Position.xy);
		materialFactor = TerrainMaterialDetail(patch[1].Position.xyz, patch[2].Position.xyz,
			max(max(materialPotential.x, materialPotential.y), max(materialPotential.z, materialPotential.w)));
	}
#endif
	result.Edge[0] = TerrainEdgeFactor(patch[0].Position.xyz, patch[2].Position.xyz, max(materialPotential.x, materialPotential.z));
	result.Edge[1] = TerrainEdgeFactor(patch[0].Position.xyz, patch[1].Position.xyz, max(materialPotential.x, materialPotential.y));
	result.Edge[2] = TerrainEdgeFactor(patch[1].Position.xyz, patch[3].Position.xyz, max(materialPotential.y, materialPotential.w));
	result.Edge[3] = TerrainEdgeFactor(patch[2].Position.xyz, patch[3].Position.xyz, max(materialPotential.z, materialPotential.w));
	float inside = TerrainDetailFactor(TerrainQuality.x, materialFactor);
	if (!TerrainRangeIntersects(min(patch[0].Position.xy, patch[3].Position.xy), max(patch[0].Position.xy, patch[3].Position.xy))) {
		inside = 1.0;
	} else if (TerrainQuality.w != 0.0) {
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
		[branch] if (materialFactor >= TerrainQuality.y || max(TerrainSurface.x, TerrainPreviousSurface.x) == 0)
			inside = materialFactor;
		else
#endif
			inside = TerrainDetailFactor(TerrainInteriorFactor(patch), materialFactor);
	}
	result.Inside[0] = max(inside, max(result.Edge[1], result.Edge[3]));
	result.Inside[1] = max(inside, max(result.Edge[0], result.Edge[2]));
#ifdef TERRAIN_REUSE_PATCH_SURFACE
	result.SurfaceCell = -1.0;
	const float2 minimum = min(patch[0].Position.xy, patch[3].Position.xy);
	const float2 maximum = max(patch[0].Position.xy, patch[3].Position.xy);
	// Only subdivided patches can reuse samples across their interior vertices.
	[branch] if (max(result.Inside[0], result.Inside[1]) > 1.0 &&
				 (TerrainRangeIntersects(minimum, maximum, TerrainPlayerRange, TerrainSurface) ||
					 TerrainRangeIntersects(minimum, maximum, TerrainPreviousPlayerRange, TerrainPreviousSurface)))
		TerrainPreparePatchSurface(patch, result);
#endif
	return result;
}

[domain("quad")]
	[partitioning("integer")]
	[outputtopology("triangle_cw")]
	[outputcontrolpoints(4)]
	[patchconstantfunc("TerrainPatchConstants")]
	[maxtessfactor(16.0)] TerrainControlPoint
	TerrainHS(InputPatch<TerrainControlPoint, 4> patch, uint index : SV_OutputControlPointID) {
		return patch[index];
	}

TerrainControlPoint TerrainInterpolate(const OutputPatch<TerrainControlPoint, 4> patch, float2 uv)
{
	// CPU patch rotation aligns this diagonal with the native checkerboard mesh.
	const float4 weights = TerrainNativeWeights(uv);
	TerrainControlPoint result = (TerrainControlPoint)0;
	[unroll] for (uint i = 0; i < 4; ++i)
	{
		result.Position += patch[i].Position * weights[i];
		result.TexCoord += patch[i].TexCoord * weights[i];
		result.Normal += patch[i].Normal * weights[i];
		result.Bitangent += patch[i].Bitangent * weights[i];
		result.Color += patch[i].Color * weights[i];
		result.Weights1 += patch[i].Weights1 * weights[i];
		result.Weights2 += patch[i].Weights2 * weights[i];
	}
	result.InstanceID = patch[0].InstanceID;
	// Explicit edge arithmetic agrees even when checkerboard rotation reverses it.
	if (uv.x == 0.0)
		result.Position.xyz = TerrainEdgePosition(patch[0].Position.xyz, patch[2].Position.xyz, uv.y);
	else if (uv.x == 1.0)
		result.Position.xyz = TerrainEdgePosition(patch[1].Position.xyz, patch[3].Position.xyz, uv.y);
	else if (uv.y == 0.0)
		result.Position.xyz = TerrainEdgePosition(patch[0].Position.xyz, patch[1].Position.xyz, uv.x);
	else if (uv.y == 1.0)
		result.Position.xyz = TerrainEdgePosition(patch[2].Position.xyz, patch[3].Position.xyz, uv.x);
	return result;
}

void TerrainSetNormal(inout TerrainControlPoint control, float2 gradient, float influence)
{
	float3 originalNormal = control.Normal.xyz * 2.0 - 1.0;
	originalNormal = dot(originalNormal, originalNormal) > 0.000001 ? normalize(originalNormal) : float3(0.0, 0.0, 1.0);
	const float3 originalTangent = float3(control.Position.w, control.Normal.w * 2.0 - 1.0, control.Bitangent.w * 2.0 - 1.0);
	const float3 originalBitangent = control.Bitangent.xyz * 2.0 - 1.0;
	const float3 surfaceNormal = normalize(float3(-gradient, 1.0));
	// Native shading is retained at the joins as well as native position.
	const float3 normal = surfaceNormal;
	float3 tangent = cross(normal, cross(originalTangent, normal));
	if (dot(tangent, tangent) < 0.000001)
		tangent = cross(abs(normal.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0), normal);
	tangent = normalize(tangent);
	const float handedness = dot(cross(originalTangent, originalBitangent), originalNormal) < 0.0 ? -1.0 : 1.0;
	const float3 bitangent = cross(normal, tangent) * handedness;
	control.Position.w = lerp(control.Position.w, tangent.x, saturate(influence));
	control.Normal = lerp(control.Normal, float4(normal * 0.5 + 0.5, tangent.y * 0.5 + 0.5), saturate(influence));
	control.Bitangent = lerp(control.Bitangent, float4(bitangent * 0.5 + 0.5, tangent.z * 0.5 + 0.5), saturate(influence));
}

void TerrainDisplaceShape(inout TerrainControlPoint control, const OutputPatch<TerrainControlPoint, 4> patch,
	float2 uv, bool surfaceNormals, TerrainFactors factors, out float previousHeight)
{
	const float3 nativePosition = control.Position.xyz;
	const float influence = TerrainInfluence(nativePosition.xy, TerrainPlayerRange, TerrainSurface);
	const float previousInfluence = TerrainInfluence(nativePosition.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface, true);
	previousHeight = nativePosition.z;
	if (max(influence, previousInfluence) <= 0.0)
		return;
	const float2 grid = clamp((nativePosition.xy + 2048.0) / 128.0, 0.0, 32.0);
	const int2 cell = min((int2)grid, 31);
	const float2 fraction = grid - cell;
	float4 samples[4], previousSamples[4];
#ifdef TERRAIN_REUSE_PATCH_SURFACE
	TerrainPatchSamples(factors, cell, samples, previousSamples);
#else
	TerrainLoadSamples(cell, samples, previousSamples);
#endif
	const float height = TerrainEvaluateSurface(samples, fraction, TerrainSurface.y, TerrainShape.x);
	control.Position.z = lerp(nativePosition.z, height, influence);
	if (previousInfluence > 0.0) {
		const float previous = TerrainSameShape() ? height :
		                                            TerrainEvaluateSurface(previousSamples, fraction, TerrainPreviousSurface.y, TerrainPreviousShape.x);
		previousHeight = lerp(nativePosition.z, previous, previousInfluence);
	}
	[branch] if (surfaceNormals && TerrainShape.w != 0.0 && influence > 0.0)
	{
		const float3 a = uv.x + uv.y <= 1.0 ? patch[0].Position.xyz : patch[3].Position.xyz;
		const float3 plane = cross(patch[1].Position.xyz - a, patch[2].Position.xyz - a);
		const float2 nativeGradient = -plane.xy / plane.z;
		const float2 smoothGradient = TerrainSurfaceGradient(samples, fraction, TerrainSurface.y, TerrainShape.x);
		const float2 gradient = lerp(nativeGradient, smoothGradient, influence) +
		                        (height - nativePosition.z) * TerrainInfluenceGradient(nativePosition.xy, TerrainPlayerRange, TerrainSurface);
		TerrainSetNormal(control, gradient, influence);
	}
}

void TerrainDisplace(inout TerrainControlPoint control, const OutputPatch<TerrainControlPoint, 4> patch,
	float2 uv, bool surfaceNormals, TerrainFactors factors, out float previousHeight, out float4 material)
{
	TerrainDisplaceShape(control, patch, uv, surfaceNormals, factors, previousHeight);
	material = 0;
#ifdef TERRAIN_MATERIAL_DISPLACEMENT
	material.z = TerrainMaterial.x > 1 && TerrainMaterialBlend.x < 1 ? 1 : TerrainMaterial.x;
	const float influence = TerrainInfluence(control.Position.xy, TerrainPlayerRange, float4(1, TerrainSurface.yzw));
	const float previousInfluence = TerrainInfluence(control.Position.xy, TerrainPreviousPlayerRange, float4(1, TerrainPreviousSurface.yzw), true);
	[branch] if (max(influence, previousInfluence) > 0)
		TerrainDisplaceMaterial(control, influence * TerrainMaterialBlend.x, previousInfluence * TerrainMaterialBlend.y, previousHeight, material);
#endif
}

void TerrainDisplace(inout TerrainControlPoint control, const OutputPatch<TerrainControlPoint, 4> patch,
	float2 uv, bool surfaceNormals, TerrainFactors factors, out float previousHeight)
{
	float4 material;
	TerrainDisplace(control, patch, uv, surfaceNormals, factors, previousHeight, material);
}
#endif
