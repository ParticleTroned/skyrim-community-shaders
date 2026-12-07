#include "/Shaders/Common/BRDF.hlsli"
#include "/Test/STF/ShaderTestFramework.hlsli"

/// @tags brdf, ggx, energy
[numthreads(1, 1, 1)] void TestGGXEnergyWhiteFurnace() {
	// For roughness 1 at normal incidence, the single-scatter integral is 1 - ln(2).
	const float singleScatterEnergy = 1.0f - log(2.0f);
	float compensation = BRDF::GGXEnergyCompensation(1.0f, 1.0f, 1.0f.xxx).x;
	ASSERT(IsTrue, abs(singleScatterEnergy * compensation - 1.0f) < 0.06f);

	float grazing = BRDF::GGXEnergyCompensation(1.0f, 0.1f, 1.0f.xxx).x;
	ASSERT(IsTrue, compensation > grazing);
}

	/// @tags brdf, ggx, energy, edge-cases
	[numthreads(1, 1, 1)] void TestGGXEnergyBounds()
{
	float3 reflectance = float3(0.0f, 0.04f, 1.0f);
	float3 smooth = BRDF::GGXEnergyCompensation(0.0f, EPSILON_DOT_CLAMP, reflectance);
	ASSERT(IsTrue, all(abs(smooth - 1.0f) < 1e-5f));
	for (uint roughnessStep = 0; roughnessStep <= 10; ++roughnessStep) {
		for (uint viewStep = 0; viewStep <= 10; ++viewStep) {
			float NdotV = max(EPSILON_DOT_CLAMP, viewStep * 0.1f);
			float3 compensation = BRDF::GGXEnergyCompensation(roughnessStep * 0.1f, NdotV, reflectance);
			ASSERT(IsTrue, all(isfinite(compensation)));
			ASSERT(IsTrue, all(compensation >= 1.0f));
			ASSERT(IsTrue, all(compensation < 4.0f));
			ASSERT(AreEqual, compensation.x, 1.0f);
			ASSERT(IsTrue, compensation.z >= compensation.y);
		}
	}
}
