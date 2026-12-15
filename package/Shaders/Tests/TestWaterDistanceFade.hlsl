#define COMPUTESHADER
#include "/Shaders/Common/WaterDistanceFade.hlsli"
#include "/Test/STF/ShaderTestFramework.hlsli"

/// @tags water, distance
/// Nearby shores retain their authored optics and distant terrain is fully concealed.
[numthreads(1, 1, 1)] void TestWaterDistanceFadeEndpoints() {
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(0, 0, 0), 0), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(4096, 0, 0), 0), 0.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(8192, 0, 0), 0), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(32768, 0, 0), 0), 1.0);
}

	/// @tags water, distance
	/// A broad, continuous transition avoids introducing a replacement opacity boundary.
	[numthreads(1, 1, 1)] void TestWaterDistanceFadeTransition()
{
	float previous = 0.0;
	for (uint step = 0; step <= 32; ++step) {
		float weight = WaterDistanceFade::Weight(float3(4096 + 128 * step, 0, 0), 0);
		ASSERT(IsTrue, weight >= previous && weight <= 1.0);
		ASSERT(IsTrue, weight - previous < 0.05);
		previous = weight;
	}
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(6144, 0, 0), 0), 0.5);
}

/// @tags water, distance, vr
/// The same surface point must have identical opacity and tint in both eyes.
[numthreads(1, 1, 1)] void TestWaterDistanceFadeStereo() {
	float3 headRelative = float3(5000, 1200, -2500);
	float3 leftOffset = float3(-2, 0.5, -0.25);
	float3 rightOffset = -leftOffset;
	float mono = WaterDistanceFade::Weight(headRelative, 0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(headRelative - leftOffset, leftOffset), mono);
	ASSERT(AreEqual, WaterDistanceFade::Weight(headRelative - rightOffset, rightOffset), mono);
}

	/// @tags water, distance
	/// Invalid surface coordinates select the fully faded appearance.
	[numthreads(1, 1, 1)] void TestWaterDistanceFadeInvalidPosition()
{
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(asfloat(0x7fc00000u), 0, 0), 0), 1.0);
	ASSERT(AreEqual, WaterDistanceFade::Weight(float3(asfloat(0x7f800000u), 0, 0), 0), 1.0);
}
