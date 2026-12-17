#pragma warning(disable: 3554)
#define LANDSCAPE
#include "TerrainTessellation/Terrain.hlsli"

struct MaterialOutput
{
	float4 Position: SV_POSITION;
	float2 UV: TEXCOORD0;
	float4 Material: TEXCOORD1;
};

TerrainControlPoint MaterialVS(uint vertex : SV_VertexID)
{
	const uint patch = vertex / 4;
	const uint corner = vertex & 3;
	TerrainControlPoint result = (TerrainControlPoint)0;
	result.Position = float4((float2(patch & 15, patch >> 4) + float2(corner & 1, corner >> 1)) * 128 - 1024, 0, 1);
	result.TexCoord = (result.Position.xy + 1024) / 128;
	result.Weights1 = TerrainEyePosition.w > 1 ? (1.0 / 6).xxxx : float4(1, 0, 0, 0);
	result.Weights2 = TerrainEyePosition.w > 1 ? float4(1.0 / 6, 1.0 / 6, 0, 0) : 0;
	return result;
}

[domain("quad")] MaterialOutput MaterialDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint, 4> patch) {
	TerrainControlPoint control = TerrainInterpolate(patch, uv);
	float previous;
	MaterialOutput result;
	TerrainDisplace(control, patch, uv, false, factors, previous, result.Material);
	result.Position = float4(control.Position.xy / 1024, .5 + control.Position.z / 1024, 1);
	result.UV = (control.Position.xy + 1024) / 128;
	return result;
}

#ifdef MATERIAL_PIXEL
#	ifdef TERRAIN_VARIATION
#		define TERRAIN_VARIATION_HLSLI
#		include "Common/TerrainStochastic.hlsli"
#	endif
struct PS_INPUT
{
	float4 LandBlendWeights1, LandBlendWeights2;
};
namespace SharedData
{
	struct Settings
	{
		float ParallaxStrength;
		bool EnableHeightBlending, EnableTerrainParallax, EnableTerrainShadowFix;
	};
	static Settings extendedMaterialSettings;
	static const float MipBias = 0;
}
namespace Permutation
{
	static const uint ExtraFeatureDescriptor = 0;
	namespace ExtraFeatureFlags
	{
		static const uint THLand0HasDisplacement = 1, THLand1HasDisplacement = 2, THLand2HasDisplacement = 4;
		static const uint THLand3HasDisplacement = 8, THLand4HasDisplacement = 16, THLand5HasDisplacement = 32, THLandHasDisplacement = 63;
	}
}
Texture2D TexColorSampler : register(t3);
Texture2D TexLandColor2Sampler : register(t4);
Texture2D TexLandColor3Sampler : register(t5);
Texture2D TexLandColor4Sampler : register(t6);
Texture2D TexLandColor5Sampler : register(t7);
Texture2D TexLandColor6Sampler : register(t8);
Texture2D TexLandTHDisp0Sampler, TexLandTHDisp1Sampler, TexLandTHDisp2Sampler;
Texture2D TexLandTHDisp3Sampler, TexLandTHDisp4Sampler, TexLandTHDisp5Sampler;
SamplerState SampTerrainParallaxSampler : register(s0);
#	include "ExtendedMaterials/ExtendedMaterials.hlsli"

float4 MaterialPS(MaterialOutput input) : SV_TARGET
{
	SharedData::extendedMaterialSettings.ParallaxStrength = 1;
	SharedData::extendedMaterialSettings.EnableHeightBlending = true;
	SharedData::extendedMaterialSettings.EnableTerrainParallax = true;
	SharedData::extendedMaterialSettings.EnableTerrainShadowFix = true;
	PS_INPUT weightsInput;
	weightsInput.LandBlendWeights1 = TerrainEyePosition.w > 1 ? (1.0 / 6).xxxx : float4(1, 0, 0, 0);
	weightsInput.LandBlendWeights2 = TerrainEyePosition.w > 1 ? float4(1.0 / 6, 1.0 / 6, 0, 0) : 0;
	float2 coords = input.UV;
	float weights[6] = { 1, 0, 0, 0, 0, 0 };
	float shadow = 1;
	[branch] if (TerrainMaterial.x < 2)
	{
		DisplacementParams parameters[6];
		float mips[6], maxDimension;
		ExtendedMaterials::InitializeTerrainMipLevels(coords, mips, maxDimension);
		[unroll] for (uint layer = 0; layer < 6; ++layer)
		{
			parameters[layer].DisplacementScale = parameters[layer].HeightScale = 1;
			parameters[layer].DisplacementOffset = parameters[layer].FlattenAmount = 0;
		}
		StochasticOffsets offsets = (StochasticOffsets)0;
#	ifdef TERRAIN_VARIATION
		offsets = ComputeStochasticOffsets((coords * .010416667) * float2(1, -1) + float2(0, 1));
#	endif
		float pixelOffset;
		if (TerrainMaterial.x == 0 || input.Material.y < .9999)
			coords = ExtendedMaterials::GetParallaxCoords(weightsInput, 256, coords, mips, maxDimension,
				float3(.6, 0, .8), float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1), .5, parameters, offsets, pixelOffset, weights, input.Material.x);
		else
			ExtendedMaterials::GetTerrainHeight(.5, weightsInput, coords, mips, parameters, 1,
				weightsInput.LandBlendWeights1, weightsInput.LandBlendWeights2.xy, offsets, weights);
		// Consume the production height weights so height-blend work cannot be optimized away.
		shadow = dot(float4(weights[0], weights[1], weights[2], weights[3]), float4(1, .9, .8, .7)) + weights[4] * .6 + weights[5] * .5;
		ExtendedMaterials::TerrainParallaxShadowContext shadowContext;
		if (ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(weightsInput, coords, mips, 1, .5, parameters, offsets, shadowContext))
			shadow *= ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(weightsInput, coords, mips,
				normalize(float3(.8, .2, .4)), 1, .5, parameters, offsets, shadowContext);
	}
	return TexColorSampler.SampleLevel(SampTerrainParallaxSampler, coords, 0) * shadow;
}

RWStructuredBuffer<float4> ResidualResults : register(u0);
[numthreads(1, 1, 1)] void ResidualCS(uint3 id : SV_DispatchThreadID) {
	SharedData::extendedMaterialSettings.ParallaxStrength = 1;
	SharedData::extendedMaterialSettings.EnableHeightBlending = false;
	SharedData::extendedMaterialSettings.EnableTerrainParallax = true;
	PS_INPUT input = (PS_INPUT)0;
	input.LandBlendWeights1.x = 1;
	DisplacementParams parameters[6];
	float mips[6], weights[6], pixelOffset;
	[unroll] for (uint layer = 0; layer < 6; ++layer)
	{
		parameters[layer].DisplacementScale = parameters[layer].HeightScale = 1;
		parameters[layer].DisplacementOffset = parameters[layer].FlattenAmount = 0;
		mips[layer] = 0;
	}
	const float2 uv = ExtendedMaterials::GetParallaxCoords(input, 100, .5.xx, mips, 1024,
		float3(.6, 0, .8), float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1), .5, parameters,
		(StochasticOffsets)0, pixelOffset, weights, id.x * .0125);
	ResidualResults[id.x] = float4(uv, pixelOffset, weights[0]);
}
#endif
