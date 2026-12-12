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
