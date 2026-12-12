#include "Common/Color.hlsli"
#include "Common/Permutation.hlsli"
#include "SnowCover/SnowColor.hlsli"

cbuffer TerrainSamples : register(b0)
{
	float4 SourceColor;
	float4 OtherColor;
	uint PBRFlags;
	uint SeamFlags;
	float Weight;
	uint SourceSlot;
	uint SourceTile;
};

#include "Common/LandscapeSeams.hlsli"
#include "Common/LightingLandscape.hlsli"

// Exercise the production layer macros with deterministic samples and no lighting.
#define SampleTerrainColor(TEX, SAMP, UV, OFFSET) TEX
#define SampleTerrainNormal(TEX, SAMP, UV, OFFSET) float4(0.5, 0.5, 1, 1)
#define SampleTerrainMaterialData(TEX, SAMP, UV, OFFSET) float4(1, 0, 1, 0)

float4 main(float4 position : SV_Position) : SV_Target0
{
	float3 blendedRGB = 0;
	float blendedAlpha = 0;
	float3 blendedNormalRGB = 0;
	float blendedNormalAlpha = 0;
	float4 blendedRMAOS = 0;
	float4 glintParameters = 0;
	LandscapeSeams::Data = (LandscapeSeams::QuadData)0;
	LandscapeSeams::Data.Flags = SeamFlags;
	uint route = (uint)position.x;
	if (route == 0) {
		LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(SourceTile, SourceColor, 0, 0, 0, 0, 0, float3(1, 1, 0), 0, Weight)
		LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(((SourceTile + 1) % 6), OtherColor, 0, 0, 0, 0, 0, float3(1, 1, 0), 0, (1 - Weight))
	} else if (route == 1) {
		LANDSCAPE_SEAMS_BLEND_EXTRA((SourceTile % 2), SourceColor, 0, 0, Weight)
		LANDSCAPE_SEAMS_BLEND_EXTRA((1 - SourceTile % 2), OtherColor, 0, 0, (1 - Weight))
	} else {
		return float4(SnowCover::SnowDiffuse(SourceColor.rgb, SourceSlot != 0, true) * Color::PBRLightingScale, 1);
	}
	return float4(Color::Diffuse(blendedRGB, true) * Color::PBRLightingScale, 1);
}
