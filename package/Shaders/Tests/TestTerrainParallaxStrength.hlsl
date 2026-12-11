#include "/Shaders/Tests/TerrainParallaxFixture.hlsli"

/// @tags parallax, terrain, shadows
[numthreads(1, 1, 1)] void TestTerrainShadowFixDisabled() {
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	SharedData::extendedMaterialSettings.EnableTerrainShadowFix = false;
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	fixtureHeightStep = true;
	StochasticOffsets offsets = { 0.0 };
	ExtendedMaterials::TerrainParallaxShadowContext context;
	bool prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, prepared);
	float qualities[5] = { 0, 0.25, 0.5, 0.75, 1.0 };
	[unroll] for (uint i = 0; i < 5; ++i)
	{
		fixtureSampleCount = 0;
		float sun = ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, 0.0, mips, float3(1, 0, 0), qualities[i], 0.0, params, offsets, context);
		ASSERT(IsTrue, abs(sun - (i == 0 ? 1.0 : 0.8)) < 1e-5);
		ASSERT(AreEqual, fixtureSampleCount, i == 0 ? 0u : 1u);
	}
}

	/// @tags parallax, terrain
	[numthreads(1, 1, 1)] void TestTerrainDepthAndBlending()
{
	float neutralWeights[6], halfWeights[6], doubleWeights[6];
	float2 neutral = SampleTerrainFixture(1.0, neutralWeights) - 0.5;
	float2 halfDepth = SampleTerrainFixture(0.5, halfWeights) - 0.5;
	float2 doubleDepth = SampleTerrainFixture(2.0, doubleWeights) - 0.5;
	ASSERT(IsTrue, abs(neutral.x) > 1e-3);
	ASSERT(IsTrue, all(abs(halfDepth - neutral * 0.5) < 1e-5));
	ASSERT(IsTrue, all(abs(doubleDepth - neutral * 2.0) < 1e-5));
	[unroll] for (uint i = 0; i < 6; ++i)
	{
		ASSERT(IsTrue, abs(neutralWeights[i] - halfWeights[i]) < 1e-5);
		ASSERT(IsTrue, abs(neutralWeights[i] - doubleWeights[i]) < 1e-5);
	}
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6], offWeights[6];
	InitializeTerrainFixture(input, params, mips);
	SharedData::extendedMaterialSettings.ParallaxStrength = 0.0;
	StochasticOffsets offsets = { 0.0 };
	float height = ExtendedMaterials::GetTerrainHeight(0.0, input, float2(0.5, 0.5), mips, params, 1.0,
		input.LandBlendWeights1, input.LandBlendWeights2.xy, offsets, offWeights);
	ASSERT(IsTrue, height < 0.0 && abs(offWeights[0] - input.LandBlendWeights1.x) > 1e-3);
	ASSERT(IsTrue, abs(offWeights[0] + offWeights[1] - 1.0) < 1e-5);
}

/// @tags parallax, terrain, shadows
[numthreads(1, 1, 1)] void TestTerrainZeroShadows() {
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	SharedData::extendedMaterialSettings.ParallaxStrength = 0.0;
	StochasticOffsets offsets = { 0.0 };
	ExtendedMaterials::TerrainParallaxShadowContext context;
	bool hasShadow = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, float2(0.5, 0.5), mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, !hasShadow && context.BaseHeight == 0.0 && context.RayScale == 0.0);
	ASSERT(AreEqual, ExtendedMaterials::GetParallaxSoftShadowMultiplierTerrain(input, float2(0.5, 0.5), mips, float3(0.6, 0.0, 0.8), context, 1.0, 0.0, params, offsets), 1.0);
	ASSERT(AreEqual, ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, float2(0.5, 0.5), mips, float3(0.6, 0.0, 0.8), 1.0, 0.0, params, offsets, context), 1.0);
}

	/// @tags parallax, terrain, shadows
	[numthreads(1, 1, 1)] void TestTerrainShadowOccluderAndTapBudget()
{
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	fixtureNearOccluder = true;
	StochasticOffsets offsets = { 0.0 };
	ExtendedMaterials::TerrainParallaxShadowContext context;
	bool prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, prepared);
	ASSERT(AreEqual, fixtureSampleCount, 1u);
	fixtureSampleCount = 0;
	float sun = ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, 0.0, mips, float3(1, 0, 0), 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, abs(sun - 0.25) < 1e-5);
	ASSERT(AreEqual, fixtureSampleCount, 4u);
	fixtureSampleCount = 0;
	float pointShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplierTerrain(input, 0.0, mips, float3(1, 0, 0), context, 1.0, 0.0, params, offsets);
	ASSERT(AreEqual, pointShadow, 1.0);
	ASSERT(AreEqual, fixtureSampleCount, 1u);
}

/// @tags parallax, terrain, shadows
[numthreads(1, 1, 1)] void TestTerrainShadowQualityAndStrength() {
	PS_INPUT input;
	DisplacementParams params[6];
	float mips[6];
	InitializeTerrainFixture(input, params, mips);
	input.LandBlendWeights1 = float4(1, 0, 0, 0);
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	fixtureHeightStep = true;
	StochasticOffsets offsets = { 0.0 };
	ExtendedMaterials::TerrainParallaxShadowContext context;
	bool prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 1.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, prepared);
	float qualities[9] = { 0.0, 0.01, 0.25, 0.26, 0.5, 0.51, 0.75, 0.76, 1.0 };
	uint expectedTaps[9] = { 0, 1, 1, 2, 2, 3, 3, 4, 4 };
	[unroll] for (uint i = 0; i < 9; i++)
	{
		fixtureSampleCount = 0;
		float shadow = ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, 0.0, mips, float3(1, 0, 0), qualities[i], 0.5, params, offsets, context);
		ASSERT(IsTrue, abs(shadow - (i == 0 ? 1.0 : 0.6)) < 1e-5);
		ASSERT(AreEqual, fixtureSampleCount, expectedTaps[i]);
	}
	fixtureSampleCount = 0;
	prepared = ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, 0.0, mips, 0.0, 0.0, params, offsets, context);
	ASSERT(IsTrue, !prepared && context.RayScale == 0.0);
	ASSERT(AreEqual, fixtureSampleCount, 0u);
}
