#ifndef TERRAIN_TESSELLATION_INCLUDED
#define TERRAIN_TESSELLATION_INCLUDED

// Rise-limited cubic interpolation is adapted from hakasapl/SmoothTerrain.
Texture2D<float> TerrainHeights : register(t0);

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
};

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
};

float TerrainGrid(int2 samplePosition)
{
	// The immutable 35-square upload includes the mirrored one-cell apron.
	return TerrainHeights.Load(int3(samplePosition + 1, 0));
}

float TerrainTangent(float previous, float knot, float next, float rise)
{
	const float slack = rise * (27.0 / 8.0);
	return clamp((next - previous) * 0.5, 3.0 * min(0.0, knot - previous) - slack,
		3.0 * max(0.0, next - knot) + slack);
}

float TerrainCurve(float4 heights, float t, float rise)
{
	const float t2 = t * t;
	const float t3 = t2 * t;
	return heights.y * (2.0 * t3 - 3.0 * t2 + 1.0) +
	       TerrainTangent(heights.x, heights.y, heights.z, rise) * (t3 - 2.0 * t2 + t) +
	       heights.z * (3.0 * t2 - 2.0 * t3) +
	       TerrainTangent(heights.y, heights.z, heights.w, rise) * (t3 - t2);
}

void TerrainLoadSamples(int2 cell, out float4 samples[4])
{
	[unroll] for (int row = -1; row <= 2; ++row)
	{
		const int2 p = cell + int2(0, row);
		samples[row + 1] = float4(TerrainGrid(p + int2(-1, 0)), TerrainGrid(p),
			TerrainGrid(p + int2(1, 0)), TerrainGrid(p + int2(2, 0)));
	}
}

float TerrainEvaluateSurface(float4 samples[4], float2 fraction, float rise)
{
	float4 rows;
	[unroll] for (int row = 0; row < 4; ++row)
		rows[row] = TerrainCurve(samples[row], fraction.x, rise * 0.5);
	return TerrainCurve(rows, fraction.y, rise * 0.5);
}

float TerrainSmoothHeight(float2 modelXY, float rise)
{
	const float2 grid = clamp((modelXY + 2048.0) / 128.0, 0.0, 32.0);
	const int2 cell = min((int2)grid, 31);
	float4 samples[4];
	TerrainLoadSamples(cell, samples);
	return TerrainEvaluateSurface(samples, grid - cell, rise);
}

float TerrainInfluence(float2 modelXY, float4 playerRange, float4 surface)
{
	// Native quad borders remain exact even when a neighbour falls back or unloads.
	const float2 border = min(modelXY - TerrainQuadBounds.xy, TerrainQuadBounds.zw - modelXY);
	const float boundary = smoothstep(0.0, 128.0, min(border.x, border.y));
	float range = 1.0;
	if (playerRange.w > 0.0) {
		const float distance = length(modelXY + TerrainWorldOrigin.xy - playerRange.xy);
		const float fade = max(1.0, playerRange.w * surface.z);
		range = smoothstep(0.0, fade, playerRange.w - distance);
	}
	return boundary * range * surface.x;
}

float TerrainHeight(float3 nativePosition, float4 playerRange, float4 surface)
{
	const float influence = TerrainInfluence(nativePosition.xy, playerRange, surface);
	if (influence <= 0.0)
		return nativePosition.z;
	return lerp(nativePosition.z, TerrainSmoothHeight(nativePosition.xy, surface.y), influence);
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
	return TerrainRangeIntersects(minimum, maximum, TerrainPlayerRange, TerrainSurface);
}

float TerrainDeviation(float3 nativePosition, float2 fraction, float4 samples[4])
{
	const float currentInfluence = TerrainInfluence(nativePosition.xy, TerrainPlayerRange, TerrainSurface);
	const float previousInfluence = TerrainInfluence(nativePosition.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface);
	if (max(currentInfluence, previousInfluence) <= 0.0)
		return 0.0;
	const float currentHeight = TerrainEvaluateSurface(samples, fraction, TerrainSurface.y);
	const float previousHeight = previousInfluence <= 0.0 || TerrainSurface.y == TerrainPreviousSurface.y ? currentHeight :
	                                                                                                        TerrainEvaluateSurface(samples, fraction, TerrainPreviousSurface.y);
	return max(abs(currentHeight - nativePosition.z) * currentInfluence, abs(previousHeight - nativePosition.z) * previousInfluence);
}

float TerrainEdgeFactor(float3 first, float3 second)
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
	if (TerrainQuality.w == 0.0)
		return TerrainQuality.x;

	const int2 start = (int2)round((first.xy + 2048.0) / 128.0);
	const int2 direction = (int2)round((second.xy - first.xy) / 128.0);
	const float4 heights = float4(TerrainGrid(start - direction), TerrainGrid(start),
		TerrainGrid(start + direction), TerrainGrid(start + 2 * direction));
	float error = 0.0;
	[unroll] for (int sampleIndex = 1; sampleIndex <= 3; ++sampleIndex)
	{
		const float t = sampleIndex * 0.25;
		const float3 samplePosition = lerp(first, second, t);
		const float height = TerrainCurve(heights, t, TerrainSurface.y * 0.5);
		const float previousInfluence = TerrainInfluence(samplePosition.xy, TerrainPreviousPlayerRange, TerrainPreviousSurface);
		const float previousHeight = previousInfluence <= 0.0 || TerrainSurface.y == TerrainPreviousSurface.y ? height : TerrainCurve(heights, t, TerrainPreviousSurface.y * 0.5);
		const float currentError = abs(height - samplePosition.z) * TerrainInfluence(samplePosition.xy, TerrainPlayerRange, TerrainSurface);
		const float previousError = abs(previousHeight - samplePosition.z) * previousInfluence;
		error = max(error, max(currentError, previousError));
	}
	return TerrainDesiredFactor(error, midpoint);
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

float4 TerrainNativeWeights(float2 uv)
{
	return uv.x + uv.y <= 1.0 ? float4(1.0 - uv.x - uv.y, uv.x, uv.y, 0.0) :
	                            float4(0.0, 1.0 - uv.y, 1.0 - uv.x, uv.x + uv.y - 1.0);
}

float TerrainInteriorFactor(InputPatch<TerrainControlPoint, 4> patch)
{
	const float2 minimum = min(patch[0].Position.xy, patch[3].Position.xy);
	float4 samples[4];
	TerrainLoadSamples((int2)round((minimum + 2048.0) / 128.0), samples);
	float error = 0.0;
	// Off-center probes detect lobes that vanish at every boundary and the center.
	[unroll] for (uint probe = 0; probe < 5; ++probe)
	{
		const float2 uv = probe == 4 ? 0.5.xx : float2((probe & 1) ? 0.75 : 0.25, (probe & 2) ? 0.75 : 0.25);
		const float4 weights = TerrainNativeWeights(uv);
		const float3 position = patch[0].Position.xyz * weights.x + patch[1].Position.xyz * weights.y +
		                        patch[2].Position.xyz * weights.z + patch[3].Position.xyz * weights.w;
		error = max(error, TerrainDeviation(position, (position.xy - minimum) / 128.0, samples));
	}
	return TerrainDesiredFactor(error, (patch[1].Position.xyz + patch[2].Position.xyz) * 0.5);
}

TerrainFactors TerrainPatchConstants(InputPatch<TerrainControlPoint, 4> patch)
{
	TerrainFactors result;
	result.Edge[0] = TerrainEdgeFactor(patch[0].Position.xyz, patch[2].Position.xyz);
	result.Edge[1] = TerrainEdgeFactor(patch[0].Position.xyz, patch[1].Position.xyz);
	result.Edge[2] = TerrainEdgeFactor(patch[1].Position.xyz, patch[3].Position.xyz);
	result.Edge[3] = TerrainEdgeFactor(patch[2].Position.xyz, patch[3].Position.xyz);
	float inside = TerrainQuality.x;
	if (!TerrainRangeIntersects(min(patch[0].Position.xy, patch[3].Position.xy), max(patch[0].Position.xy, patch[3].Position.xy))) {
		inside = 1.0;
	} else if (TerrainQuality.w != 0.0) {
		inside = TerrainInteriorFactor(patch);
	}
	result.Inside[0] = max(inside, max(result.Edge[1], result.Edge[3]));
	result.Inside[1] = max(inside, max(result.Edge[0], result.Edge[2]));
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
#endif
