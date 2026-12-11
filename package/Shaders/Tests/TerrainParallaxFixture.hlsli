#include "/Test/STF/ShaderTestFramework.hlsli"

#define LANDSCAPE
#define TERRAIN_VARIATION
#define TERRAIN_VARIATION_HLSLI
struct StochasticOffsets
{
	float unused;
};
struct PS_INPUT
{
	float4 LandBlendWeights1;
	float4 LandBlendWeights2;
};
static float fixtureHeight = 0.25;
static float fixtureSlope = 0.0;
static bool fixtureNearOccluder = false;
static bool fixtureHeightStep = false;
static float fixtureUVScale = 1.0;
static uint fixtureSampleCount = 0;
// Analytic samples exercise production terrain blending without texture bindings.
float4 StochasticEffectParallax(Texture2D tex, SamplerState samp, float2 uv, float mip, StochasticOffsets offsets)
{
	fixtureSampleCount++;
	float x = uv.x / fixtureUVScale;
	if (fixtureNearOccluder)
		return 0.5 + ((x > 0.01 && x < 0.06) ? 0.125 : 0.0);
	if (fixtureHeightStep)
		return 0.5 + (x > 0.0 ? 0.05 : 0.0);
	return fixtureHeight + fixtureSlope * x;
}
namespace SharedData
{
	struct Settings
	{
		float ParallaxStrength;
		bool EnableHeightBlending;
		bool EnableTerrainParallax;
		bool EnableTerrainShadowFix;
	};
	static Settings extendedMaterialSettings;
	static const float MipBias = 0.0;
}
namespace Permutation
{
	static const uint ExtraFeatureDescriptor = 0;
	namespace ExtraFeatureFlags
	{
		static const uint THLand0HasDisplacement = 1;
		static const uint THLand1HasDisplacement = 2;
		static const uint THLand2HasDisplacement = 4;
		static const uint THLand3HasDisplacement = 8;
		static const uint THLand4HasDisplacement = 16;
		static const uint THLand5HasDisplacement = 32;
		static const uint THLandHasDisplacement = 63;
	}
}
Texture2D TexColorSampler, TexLandColor2Sampler, TexLandColor3Sampler, TexLandColor4Sampler, TexLandColor5Sampler, TexLandColor6Sampler;
Texture2D TexLandTHDisp0Sampler, TexLandTHDisp1Sampler, TexLandTHDisp2Sampler, TexLandTHDisp3Sampler, TexLandTHDisp4Sampler, TexLandTHDisp5Sampler;
#if defined(TRUE_PBR)
namespace PBR
{
	namespace Flags
	{
		static const uint InterlayerParallax = 1u << 7;
	}
	namespace TerrainFlags
	{
		static const uint LandTile0HasDisplacement = 1u << 6;
		static const uint LandTile1HasDisplacement = 1u << 7;
		static const uint LandTile2HasDisplacement = 1u << 8;
		static const uint LandTile3HasDisplacement = 1u << 9;
		static const uint LandTile4HasDisplacement = 1u << 10;
		static const uint LandTile5HasDisplacement = 1u << 11;
	}
}
static uint PBRFlags = 0;
Texture2D TexLandDisplacement0Sampler, TexLandDisplacement1Sampler, TexLandDisplacement2Sampler;
Texture2D TexLandDisplacement3Sampler, TexLandDisplacement4Sampler, TexLandDisplacement5Sampler;
#endif
SamplerState SampTerrainParallaxSampler;
#include "/Shaders/ExtendedMaterials/ExtendedMaterials.hlsli"

void InitializeTerrainFixture(out PS_INPUT input, out DisplacementParams params[6], out float mips[6])
{
	input.LandBlendWeights1 = float4(0.6, 0.4, 0, 0);
	input.LandBlendWeights2 = 0;
	[unroll] for (uint i = 0; i < 6; ++i)
	{
		params[i].DisplacementScale = 1.0;
		params[i].DisplacementOffset = 0.0;
		params[i].HeightScale = i == 0 ? 1.0 : 0.5;
		params[i].FlattenAmount = 0.0;
		mips[i] = 0.0;
	}
	SharedData::extendedMaterialSettings.EnableHeightBlending = true;
	SharedData::extendedMaterialSettings.EnableTerrainParallax = true;
	SharedData::extendedMaterialSettings.EnableTerrainShadowFix = true;
	fixtureHeight = 0.25;
	fixtureSlope = 0.0;
	fixtureNearOccluder = false;
	fixtureHeightStep = false;
	fixtureUVScale = 1.0;
	fixtureSampleCount = 0;
#if defined(TRUE_PBR)
	PBRFlags = ExtendedMaterials::TERRAIN_DISPLACEMENT_MASK;
#endif
}

float2 SampleTerrainFixture(float strength, out float weights[6])
{
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	SharedData::extendedMaterialSettings.ParallaxStrength = strength;
	StochasticOffsets offsets = { 0.0 };
	float pixelOffset;
	return ExtendedMaterials::GetParallaxCoords(input, 100.0, float2(0.5, 0.5), mips, 1024.0,
		float3(0.6, 0.0, 0.8), float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1), 0.0, params, offsets, pixelOffset, weights);
}
