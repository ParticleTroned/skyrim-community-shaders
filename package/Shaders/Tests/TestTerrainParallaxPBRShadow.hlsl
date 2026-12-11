#define TRUE_PBR
#include "/Shaders/Tests/TerrainParallaxFixture.hlsli"

/// @tags parallax, terrain, shadows, pbr
[numthreads(1, 1, 1)] void TestTerrainPBRShadowScale() {
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	fixtureNearOccluder = true;
	StochasticOffsets offsets = { 0.0 };
	float scales[5] = { 0.01, 0.05, 0.1, 1.0, 4.0 };
	[unroll] for (uint i = 0; i < 5; i++)
	{
		params[0].HeightScale = scales[i];
		fixtureUVScale = scales[i];
		ExtendedMaterials::TerrainParallaxShadowContext context;
		bool prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
		ASSERT(IsTrue, prepared);
		float sun = ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, 0.0, mips, float3(1, 0, 0), 1.0, 0.0, params, offsets, context);
		ASSERT(IsTrue, abs(sun - 0.25) < 1e-5);
	}
}

	/// @tags parallax, terrain, shadows, pbr
	[numthreads(1, 1, 1)] void TestTerrainPBRFlatShadowSkip()
{
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	StochasticOffsets offsets = { 0.0 };
	ExtendedMaterials::TerrainParallaxShadowContext context;
	params[0].HeightScale = 0.009;
	bool prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, !prepared && context.RayScale == 0.0);
	float shadow = ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, 0.0, mips, float3(1, 0, 0), 1.0, 0.0, params, offsets, context);
	ASSERT(AreEqual, shadow, 1.0);
	ASSERT(AreEqual, fixtureSampleCount, 0u);
	params[0].HeightScale = 1.0;
	PBRFlags = 0;
	prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, !prepared);
	ASSERT(AreEqual, fixtureSampleCount, 0u);
}
