#ifndef TERRAIN_MATERIAL_DISPLACEMENT_INCLUDED
#define TERRAIN_MATERIAL_DISPLACEMENT_INCLUDED

#include "Common/TerrainHeightBlend.hlsli"
#include "Common/TerrainStochastic.hlsli"

Texture2D<float4> TerrainMaterialHeights[6] : register(t3);
Texture2D<uint4> TerrainMaterialAttributes : register(t9);
SamplerState TerrainMaterialSampler : register(s0);
static const float TerrainMaterialLayerThreshold = 0.01;

cbuffer TerrainMaterialParameters : register(b7)
{
	float4 TerrainMaterialUVTransform;
	float4 TerrainMaterialLandBlend;
	float4 TerrainMaterialLayers[6];
	float4 TerrainMaterialGeometry;
};

float4 TerrainUnpackWeights(uint packed)
{
	return float4(packed & 255, (packed >> 8) & 255, (packed >> 16) & 255, packed >> 24) / 255.0;
}

void TerrainMaterialCoordinates(float2 position, out float2 uv, out float4 weights1, out float2 weights2)
{
	const float2 grid = clamp((position - TerrainQuadBounds.xy) / 128.0, 0.0, 16.0);
	const int2 cell = min((int2)grid, 15);
	const float2 fraction = grid - cell;
	const float4 weights = ((cell.x ^ cell.y) & 1) == 0 ?
	                           (fraction.x >= fraction.y ? float4(1 - fraction.x, fraction.x - fraction.y, 0, fraction.y) :
														   float4(1 - fraction.y, 0, fraction.y - fraction.x, fraction.x)) :
	                           TerrainNativeWeights(fraction);
	const uint omittedCorner = ((cell.x ^ cell.y) & 1) == 0 ? (fraction.x >= fraction.y ? 2 : 1) :
	                                                          (fraction.x + fraction.y <= 1 ? 3 : 0);
	uv = 0;
	weights1 = 0;
	weights2 = 0;
	// Retain the native triangle's corner order while omitting its zero-weight fourth corner.
	[unroll] for (uint index = 0; index < 3; ++index)
	{
		const uint corner = index + (index >= omittedCorner ? 1 : 0);
		const uint4 attributes = TerrainMaterialAttributes.Load(int3(cell + int2(corner & 1, corner >> 1), 0));
		uv += float2(f16tof32(attributes.x), f16tof32(attributes.x >> 16)) * weights[corner];
		weights1 += TerrainUnpackWeights(attributes.y) * weights[corner];
		weights2 += TerrainUnpackWeights(attributes.z).xy * weights[corner];
	}
	uv = uv * TerrainMaterialUVTransform.zw + TerrainMaterialUVTransform.xy;
}

// Every pass samples the same explicit mip and lattice; view/shadow derivatives cannot change the surface.
float TerrainMaterialHeight(TerrainControlPoint control)
{
	float2 uv, weights2;
	float4 weights1;
#if defined(LANDSCAPE) && !defined(TERRAIN_DECAL_FOLLOW)
	uv = control.TexCoord * TerrainMaterialUVTransform.zw + TerrainMaterialUVTransform.xy;
	weights1 = control.Weights1;
	weights2 = control.Weights2.xy;
#else
	TerrainMaterialCoordinates(control.Position.xy, uv, weights1, weights2);
#endif
	StochasticOffsets offsets = (StochasticOffsets)0;
	if (TerrainMaterial.w != 0)
		offsets = ComputeStochasticOffsets((uv * 0.010416667 + TerrainMaterialLandBlend.xy) * float2(1, -1) + float2(0, 1));
	float heights[6] = { 0, 0, 0, 0, 0, 0 };
	const float layerWeights[6] = { weights1.x, weights1.y, weights1.z, weights1.w, weights2.x, weights2.y };
	[unroll] for (uint layer = 0; layer < 6; ++layer)
	{
		const float weight = layerWeights[layer];
		[branch] if (weight > TerrainMaterialLayerThreshold && TerrainMaterialLayers[layer].x > 0)
		{
			float4 sample;
			if (TerrainMaterial.w != 0)
				sample = StochasticEffectParallax(TerrainMaterialHeights[layer], TerrainMaterialSampler, uv, TerrainMaterialLayers[layer].z, offsets);
			else
				sample = TerrainMaterialHeights[layer].SampleLevel(TerrainMaterialSampler, uv, TerrainMaterialLayers[layer].z);
			const float height = sample[(uint)TerrainMaterialLayers[layer].y];
			heights[layer] = isfinite(height) ? (saturate(height) - 0.5) * TerrainMaterialLayers[layer].x : 0;
		}
	}
	float weights[6], height;
	TerrainHeightBlend::ProcessTerrainHeightWeights(TerrainMaterialGeometry.y, weights1, weights2, heights, weights, height);
	return isfinite(height) ? height * 0.1 : 0;
}

void TerrainDisplaceMaterial(inout TerrainControlPoint control, float influence, float previousInfluence,
	inout float previousHeight, out float4 material)
{
	const float height = TerrainMaterialHeight(control) * TerrainMaterialGeometry.x;
	const float current = clamp(height * TerrainMaterial.z, -TerrainMaterialGeometry.w, TerrainMaterialGeometry.w) * influence;
	const float previous = TerrainPreviousMaterial.x > 0 ?
	                           clamp(height * TerrainPreviousMaterial.z, -TerrainMaterialGeometry.w, TerrainMaterialGeometry.w) * previousInfluence :
	                           0;
	control.Position.z += current;
	previousHeight += previous;
	material = float4(current / TerrainMaterialGeometry.x, influence, TerrainMaterial.x > 1 && TerrainMaterialBlend.x < 1 ? 1 : TerrainMaterial.x, 0);
}

#endif
