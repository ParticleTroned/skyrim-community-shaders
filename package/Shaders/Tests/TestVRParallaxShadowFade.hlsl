#include "/Shaders/Tests/TestParallaxStrength.hlsl"

/// @tags parallax, materials, shadows, vr
[numthreads(1, 1, 1)] void TestVRParallaxShadowDistanceFade() {
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowFade(0.0, false), 1.0);
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowFade(1024.0, false), 1.0);
	float middle = ExtendedMaterials::GetVRParallaxShadowFade(1536.0, false);
	ASSERT(IsTrue, middle > 0.0 && middle < 1.0);
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowFade(2048.0, false), 0.0);
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowFade(8000.0, false), 0.0);
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowFade(8000.0, true), 1.0);
}

	/// @tags parallax, materials, shadows, vr
	[numthreads(1, 1, 1)] void TestVRParallaxShadowFadeSampling()
{
	fixtureSlope = 0.25;
	fixtureHeight = 0.125;
	float nearShadow = SampleParallaxShadowFixture(1.0);
	ASSERT(IsTrue, nearShadow < 1.0);
	float previous = 1.0;
	[unroll] for (uint i = 0; i <= 8; ++i)
	{
		float distance = 1024.0 + i * 128.0;
		float fade = ExtendedMaterials::GetVRParallaxShadowFade(distance, false);
		ASSERT(IsTrue, fade <= previous && fade >= 0.0);
		ASSERT(IsTrue, abs(fade + ExtendedMaterials::GetParallaxDistanceBlend(distance) - 1.0) < 1e-6);
		float shadow = SampleParallaxShadowFixture(1.0, fade);
		ASSERT(IsTrue, abs(shadow - lerp(1.0, nearShadow, fade)) < 1e-6);
		previous = fade;
	}
	fixtureHeightSamples = 0;
	ASSERT(AreEqual, SampleParallaxShadowFixture(1.0, ExtendedMaterials::GetVRParallaxShadowFade(8000.0, false)), 1.0);
	ASSERT(AreEqual, fixtureHeightSamples, 0u);
	ASSERT(AreEqual, SampleParallaxShadowFixture(1.0, ExtendedMaterials::GetVRParallaxShadowFade(8000.0, true)), nearShadow);
	ASSERT(IsTrue, fixtureHeightSamples > 0);
}

float SampleParallaxShadowSizeFade(float distanceFade, float3 light, DisplacementParams params, float2 dx, float2 dy)
{
	ExtendedMaterials::VRParallaxShadowContext context = ExtendedMaterials::PrepareVRParallaxShadowContext(distanceFade, params, dx, dy);
	return ExtendedMaterials::GetVRParallaxShadowSizeFade(context, light);
}

float ParallaxShadowFadeForReach(float reachPixels, float distance = 8000.0, bool interlayer = false)
{
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	DisplacementParams params = { 1.0, 0.0, 1.0, 0.0 };
	return SampleParallaxShadowSizeFade(
		ExtendedMaterials::GetVRParallaxShadowFade(distance, interlayer), float3(0.6, 0.0, 0.8), params,
		float2(0.06 / reachPixels, 0), float2(0, 0.02));
}

/// @tags parallax, materials, shadows, vr
[numthreads(1, 1, 1)] void TestVRParallaxShadowSharedContext() {
	DisplacementParams params = { 1.0, 0.0, 1.0, 0.0 };
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	ExtendedMaterials::VRParallaxShadowContext context = ExtendedMaterials::PrepareVRParallaxShadowContext(
		0.0, params, float2(0.03, 0), float2(0, 0.01));
	ASSERT(IsTrue, context.HasScreenTransform);
	ASSERT(IsTrue, abs(ExtendedMaterials::GetVRParallaxShadowSizeFade(context, float3(0.6, 0, 0.8)) - 0.5) < 1e-6);
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowSizeFade(context, float3(0, 0.6, 0.8)), 1.0);
	ASSERT(IsTrue, ExtendedMaterials::GetVRParallaxShadowSizeFade(context, float3(0.3, 0, 0.95)) < 1e-6);
	ASSERT(IsTrue, abs(ExtendedMaterials::GetVRParallaxShadowSizeFade(context, float3(-0.6, 0, 0.8)) - 0.5) < 1e-6);
	ASSERT(AreEqual, context.DistanceFade, 0.0);
	float invalid = asfloat(0x7fc00000u);
	context = ExtendedMaterials::PrepareVRParallaxShadowContext(1.0, params, invalid, invalid);
	ASSERT(IsFalse, context.HasScreenTransform);
	ASSERT(IsTrue, all(context.RayToScreen == 0.0));
	ASSERT(AreEqual, ExtendedMaterials::GetVRParallaxShadowSizeFade(context, invalid), 1.0);
}

	/// @tags parallax, materials, shadows, vr
	[numthreads(1, 1, 1)] void TestVRParallaxShadowSizeSampling()
{
	fixtureSlope = 0.25;
	fixtureHeight = 0.125;
	float fullShadow = SampleParallaxShadowFixture(1.0);
	ASSERT(IsTrue, fullShadow < 1.0);
	fixtureHeightSamples = 0;
	ASSERT(AreEqual, SampleParallaxShadowFixture(1.0, ParallaxShadowFadeForReach(0.5)), 1.0);
	ASSERT(AreEqual, fixtureHeightSamples, 0u);
	ASSERT(AreEqual, SampleParallaxShadowFixture(1.0, ParallaxShadowFadeForReach(4.0)), fullShadow);
	ASSERT(IsTrue, fixtureHeightSamples > 0);
	ASSERT(IsTrue, abs(SampleParallaxShadowFixture(1.0, ParallaxShadowFadeForReach(2.0)) - lerp(1.0, fullShadow, 0.5)) < 1e-6);
}

/// @tags parallax, materials, shadows, vr
[numthreads(1, 1, 1)] void TestVRParallaxShadowSizeTransition() {
	ASSERT(IsTrue, ParallaxShadowFadeForReach(1.0) < 1e-6);
	ASSERT(AreEqual, ParallaxShadowFadeForReach(3.0), 1.0);
	float previous = 0.0;
	[unroll] for (uint i = 0; i <= 16; ++i)
	{
		float current = ParallaxShadowFadeForReach(1.0 + i / 8.0);
		ASSERT(IsTrue, current >= previous && current <= 1.0);
		previous = current;
	}
	ASSERT(AreEqual, ParallaxShadowFadeForReach(0.5, 100.0), 1.0);
	ASSERT(AreEqual, ParallaxShadowFadeForReach(0.5, 8000.0, true), 1.0);
	ASSERT(AreEqual, ParallaxShadowFadeForReach(0.5, 1536.0), ExtendedMaterials::GetVRParallaxShadowFade(1536.0, false));
	ASSERT(AreEqual, ParallaxShadowFadeForReach(4.0, 1536.0), 1.0);
}

	/// @tags parallax, materials, shadows, vr
	[numthreads(1, 1, 1)] void TestVRParallaxShadowSizeScales()
{
	DisplacementParams params = { 1.0, 0.0, 1.0, 0.0 };
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	float3 light = float3(0.6, 0.0, 0.8);
	float2 dx = float2(0.03, 0), dy = float2(0, 0.03);
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, light, params, dx, dy) - 0.5) < 1e-6);
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, float3(0, 0.6, 0.8), params, dx, dy) - 0.5) < 1e-6);
	ASSERT(IsTrue, SampleParallaxShadowSizeFade(0, light, params, dx * 2, dy * 2) < 1e-6);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, dx * 0.5, dy * 0.5), 1.0);
	params.HeightScale = 0.5;
	ASSERT(IsTrue, SampleParallaxShadowSizeFade(0, light, params, dx, dy) < 1e-6);
	SharedData::extendedMaterialSettings.ParallaxStrength = 2.0;
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, light, params, dx, dy) - 0.5) < 1e-6);
	SharedData::extendedMaterialSettings.ParallaxStrength = 0.0;
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, dx, dy), 0.0);
}

/// @tags parallax, materials, shadows, vr
[numthreads(1, 1, 1)] void TestVRParallaxShadowSizeUvTransform() {
	DisplacementParams params = { 1.0, 0.0, 1.0, 0.0 };
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	float2 dx = float2(0.02, 0.01), dy = float2(-0.01, 0.03);
	float3 light = float3((3.0 * dx - 4.0 * dy) / 0.1, 0);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, dx, dy), 1.0);
	float expected = smoothstep(1.0, 3.0, 2.5);
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, light, params, dx * 2, dy * 2) - expected) < 1e-5);
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, light, params, -dx * 2, dy * 2) - expected) < 1e-5);
	params.HeightScale = 1e-15;
	ASSERT(IsTrue, abs(SampleParallaxShadowSizeFade(0, light, params, dx * 2e-15, dy * 2e-15) - expected) < 1e-5);
}

	/// @tags parallax, materials, shadows, vr
	[numthreads(1, 1, 1)] void TestVRParallaxShadowSizeInvalidUv()
{
	DisplacementParams params = { 1.0, 0.0, 1.0, 0.0 };
	SharedData::extendedMaterialSettings.ParallaxStrength = 1.0;
	float3 light = float3(0.6, 0, 0.8);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, 0, 0), 1.0);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, float2(1, 1), float2(2, 2)), 1.0);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, float2(1, 1), float2(1, 1.000001)), 1.0);
	float invalid = asfloat(0x7fc00000u), infinite = asfloat(0x7f800000u);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, invalid, float2(0, 0.03)), 1.0);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, light, params, infinite, float2(0, 0.03)), 1.0);
	ASSERT(AreEqual, SampleParallaxShadowSizeFade(0, invalid, params, float2(0.03, 0), float2(0, 0.03)), 1.0);
}
