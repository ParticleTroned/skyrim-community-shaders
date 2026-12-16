#define COMPUTESHADER
#include "/Shaders/Common/WaterDistanceFade.hlsli"
#include "/Test/STF/ShaderTestFramework.hlsli"

/// @tags water, distance
/// Nearby shores retain their authored optics and distant terrain is fully concealed.
[numthreads(1, 1, 1)] void TestWaterDistanceFadeEndpoints() {
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(0, 0, 0), 0, 1024), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(4096, 0, 0), 0, 1024), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(8192, 0, 0), 0, 1024), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(32768, 0, 0), 0, 1024), 1.0);
}

	/// @tags water, distance
	/// A broad, continuous transition avoids introducing a replacement opacity boundary.
	[numthreads(1, 1, 1)] void TestWaterDistanceFadeTransition()
{
	float previous = 0.0;
	for (uint step = 0; step <= 32; ++step) {
		float weight = WaterDistanceFade::Weight(float3(4096 + 128 * step, 0, 0), 0, 1024);
		ASSERT(IsTrue, weight >= previous && weight <= 1.0);
		ASSERT(IsTrue, weight - previous < 0.05);
		previous = weight;
	}
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(6144, 0, 0), 0, 1024), 0.5);
}

/// @tags water, distance, shore
/// A distant bank retains its original transparency before fading inward with depth.
[numthreads(1, 1, 1)] void TestWaterDistanceFadeShallows() {
	float3 distantSurface = float3(32768, 0, 0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(distantSurface, 0, -1), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(distantSurface, 0, 0), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(distantSurface, 0, 96), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(distantSurface, 0, 144), 0.5);
	ASSERT(AreEqual, WaterDistanceFade::Weight(distantSurface, 0, 192), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(6144, 0, 0), 0, 144), 0.25);
	float previous = 0.0;
	for (uint step = 0; step <= 32; ++step) {
		float weight = WaterDistanceFade::Weight(distantSurface, 0, 96 + 3 * step);
		ASSERT(IsTrue, weight >= previous && weight <= 1.0);
		ASSERT(IsTrue, weight - previous < 0.05);
		previous = weight;
	}
}

	/// @tags water, distance, refraction
	/// Distorted deep samples fade without changing matched shallows or reopening deep water.
	[numthreads(1, 1, 1)] void TestWaterDistanceFadeRefraction()
{
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.0, 1.0, 64.0), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.0, 1.0, 144.0), 0.5);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.0, 1.0, 256.0), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(1.0, 1.0, 64.0), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.0, 0.0, 256.0), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.0, 0.5, 144.0), 0.25);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.5, 1.0, -1.0), 0.5);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.5, 1.0, asfloat(0x7fc00000u)), 0.5);
	ASSERT(AreEqual, WaterDistanceFade::RefractionWeight(0.5, 1.0, asfloat(0x7f800000u)), 0.5);
}

/// @tags water, distance, vr
/// The same surface point must have identical opacity and tint in both eyes.
[numthreads(1, 1, 1)] void TestWaterDistanceFadeStereo() {
	float3 headRelative = float3(5000, 1200, -2500);
	float3 leftOffset = float3(-2, 0.5, -0.25);
	float3 rightOffset = -leftOffset;
	float mono = WaterDistanceFade::Weight(headRelative, 0, 144);
	ASSERT(AreEqual, WaterDistanceFade::Weight(headRelative - leftOffset, leftOffset, 144), mono);
	ASSERT(AreEqual, WaterDistanceFade::Weight(headRelative - rightOffset, rightOffset, 144), mono);
}

	/// @tags water, distance
	/// Unknown depths fail closed without erasing known shallows or nearby water.
	[numthreads(1, 1, 1)] void TestWaterDistanceFadeInvalidPosition()
{
	float nanValue = asfloat(0x7fc00000u);
	float infValue = asfloat(0x7f800000u);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(nanValue, 0, 0), 0, 1024), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(infValue, 0, 0), 0, 1024), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(nanValue, 0, 0), 0, 64), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(8192, 0, 0), 0, nanValue), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(8192, 0, 0), 0, infValue), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(2048, 0, 0), 0, nanValue), 0.0);
}
