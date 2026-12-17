// Implements stochastic noise sampling for terrain textures to reduce tiling artifacts and improve visual quality.
// Based on paper "Procedural Stochastic Textures by Tiling and Blending" by Thomas Deliot & Eric Heitz.
// https://eheitzresearch.wordpress.com/722-2/

#ifndef TERRAIN_VARIATION_HLSLI
#define TERRAIN_VARIATION_HLSLI

#define TERRAIN_VARIATION_HAS_STOCHASTIC_NORMAL 1
#define TERRAIN_VARIATION_HAS_STOCHASTIC_MATERIAL_DATA 1

#include "Common/SharedData.hlsli"

#include "Common/TerrainStochastic.hlsli"

static float2 g_terrainStochasticDdx;
static float2 g_terrainStochasticDdy;
static float g_terrainStochasticMipBiasScale;

// Capture gradients before parallax and per-layer branches; hashed offsets must not affect filtering.
inline void InitializeTerrainStochasticGradients(float2 uvDdx, float2 uvDdy)
{
	g_terrainStochasticDdx = uvDdx;
	g_terrainStochasticDdy = uvDdy;
	g_terrainStochasticMipBiasScale = exp2(SharedData::MipBias);
}

// Match each caller's biased or unbiased sampling while retaining the anisotropic footprint.
inline void SampleTerrainStochasticTaps(Texture2D tex, SamplerState samp, float2 uv, StochasticOffsets offsets,
	bool applyMipBias, out float4 sample1, out float4 sample2)
{
	float biasScale = applyMipBias ? g_terrainStochasticMipBiasScale : 1.0;
	float2 uvDdx = g_terrainStochasticDdx * biasScale;
	float2 uvDdy = g_terrainStochasticDdy * biasScale;
	sample1 = tex.SampleGrad(samp, uv + offsets.offset1, uvDdx, uvDdy);
	sample2 = tex.SampleGrad(samp, uv + offsets.offset2, uvDdx, uvDdy);
}

// Stochastic sampling function for Terrain LOD & LOD Mask.
inline float4 StochasticSampleLOD(float rnd, Texture2D tex, SamplerState samp, float2 uv)
{
	float2 cellID = floor(uv * 255437.0);
	float2 offset1 = hashLOD(cellID) * 0.08;
	float2 offset2 = hashLOD(cellID + 127.0) * 0.08;

	// Cheap pseudo-rotation using simple transforms
	float2 jitter = float2(rnd - 0.5, frac(rnd * STOCHASTIC_LOD_PHI) - 0.5);
	float2 j1 = (offset1 + jitter) * 0.01;
	float2 j2 = (offset2 + float2(jitter.y, -jitter.x)) * 0.01;
	float4 s1 = tex.SampleBias(samp, uv + j1, SharedData::MipBias);
	float4 s2 = tex.SampleBias(samp, uv + j2, SharedData::MipBias);

	// Simple 2-sample blend weighted toward first sample
	return lerp(s2, s1, STOCHASTIC_LOD_BLEND);
}

// Main stochastic sampling function
inline float4 StochasticEffect(Texture2D tex, SamplerState samp, float2 uv, StochasticOffsets offsets, bool applyMipBias)
{
	float4 s1, s2;
	SampleTerrainStochasticTaps(tex, samp, uv, offsets, applyMipBias, s1, s2);

	// Height calculation - use luminance for RGB data, alpha when available
	float h1 = lerp(dot(s1.rgb, LUMINANCE_WEIGHTS), s1.a, step(0.001, s1.a));
	float h2 = lerp(dot(s2.rgb, LUMINANCE_WEIGHTS), s2.a, step(0.001, s2.a));
	return StochasticBlendTwoSamples(s1, s2, offsets.tap1Weight, h1, h2);
}

// Sample packed material channels without height/luminance weighting so roughness,
// AO, metallic, and F0 do not acquire high-contrast stochastic cell edges.
inline float4 StochasticEffectMaterialData(Texture2D tex, SamplerState samp, float2 uv, StochasticOffsets offsets, bool applyMipBias)
{
	float4 s1, s2;
	SampleTerrainStochasticTaps(tex, samp, uv, offsets, applyMipBias, s1, s2);
	return lerp(s2, s1, offsets.tap1Weight);
}

// Decode and normalize stochastic normal taps before re-encoding them. Blending
// encoded normals directly shortens them and destabilizes specular lighting.
inline float4 StochasticEffectNormal(Texture2D tex, SamplerState samp, float2 uv, StochasticOffsets offsets, bool applyMipBias)
{
	float4 s1, s2;
	SampleTerrainStochasticTaps(tex, samp, uv, offsets, applyMipBias, s1, s2);
	float3 blendedNormal = lerp(s2.xyz * 2.0 - 1.0, s1.xyz * 2.0 - 1.0, offsets.tap1Weight);
	float normalLengthSq = dot(blendedNormal, blendedNormal);
	blendedNormal = normalLengthSq > 1e-8 ? blendedNormal * rsqrt(normalLengthSq) : float3(0.0, 0.0, 1.0);
	return float4(blendedNormal * 0.5 + 0.5, lerp(s2.a, s1.a, offsets.tap1Weight));
}

#endif  // TERRAIN_VARIATION_HLSLI
