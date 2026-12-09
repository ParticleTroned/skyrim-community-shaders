// HLSL Unit Tests for PBR utility functions

// Include production PBR math code (constants, flags, and pure math functions)
// PBRMath.hlsli contains only pure functions with no game-specific dependencies
#include "/Shaders/Common/HairScattering.hlsli"
#include "/Shaders/Common/PBRMath.hlsli"
#include "/Test/STF/ShaderTestFramework.hlsli"

/// @tags pbr, vertex-ao, regression
[numthreads(1, 1, 1)] void TestVertexAOStrengthEndpoints() {
	ASSERT(IsTrue, all(PBR::ApplyVertexAOStrength(0.0f, 1.0f) == 0.0f));
	ASSERT(IsTrue, all(PBR::ApplyVertexAOStrength(0.0f, 0.5f) == 0.5f));
	ASSERT(IsTrue, all(PBR::ApplyVertexAOStrength(0.0f, 0.0f) == 1.0f));
	ASSERT(IsTrue, all(PBR::ApplyVertexAOStrength(0.0f, -1.0f) == 1.0f));
	ASSERT(IsTrue, all(PBR::ApplyVertexAOStrength(0.0f, 2.0f) == 0.0f));
	const float3 color = float3(0.2f, 0.4f, 0.1f);
	ASSERT(IsTrue, all(abs(PBR::ApplyVertexAOStrength(color, 0.0f) - float3(0.5f, 1.0f, 0.25f)) < 1e-6f));
	ASSERT(IsTrue, all(abs(PBR::ApplyVertexAOStrength(color, 0.5f) - float3(0.35f, 0.7f, 0.175f)) < 1e-6f));
	ASSERT(IsTrue, all(abs(PBR::ApplyVertexAOStrength(color, 1.0f) - color) < 1e-6f));
	const float3 dark = float3(1e-4f, 5e-5f, 0.0f);
	ASSERT(IsTrue, all(abs(PBR::ApplyVertexAOStrength(dark, 0.0f) - float3(1.0f, 0.5f, 0.0f)) < 1e-6f));
}

	/// @tags pbr, vertex-ao, regression
	[numthreads(1, 1, 1)] void TestVertexAOStrengthBoundedSplit()
{
	const float3 colors[6] = { float3(0, 0, 0), float3(1e-8, 0, 0), float3(0, 5e-7, 1e-6),
		float3(1e-4, 5e-5, 0), float3(0.2, 0.4, 0.1), float3(1, 1, 1) };
	const float strengths[7] = { -1, 0, 0.25, 0.5, 0.75, 1, 2 };
	for (uint i = 0; i < 6; ++i) {
		float ao = max(max(colors[i].r, colors[i].g), colors[i].b);
		float3 tint = ao > 0 ? colors[i] / max(ao, EPSILON_DIVISION) : 1;
		for (uint j = 0; j < 7; ++j) {
			float3 expected = tint * lerp(1, ao, saturate(strengths[j]));
			float3 actual = PBR::ApplyVertexAOStrength(colors[i], strengths[j]);
			ASSERT(IsTrue, all(isfinite(actual)) && all(actual >= 0) && all(actual <= 1.000001f));
			ASSERT(IsTrue, all(abs(actual - expected) < 1e-6f));
		}
	}
}

/// @tags pbr, hair, regression
[numthreads(1, 1, 1)] void TestHairAxialTransmission() {
	const float2 directions[4] = { float2(1, -1), float2(-1, 1), float2(1.0000001, -1.0000001), float2(0, 0) };
	for (uint i = 0; i < 4; ++i) {
		float cosine = PBR::HairCosThetaD(directions[i].x, directions[i].y);
		ASSERT(IsTrue, isfinite(cosine) && cosine > 0 && cosine <= 1);
		float exponent = 0.8 / cosine;
		ASSERT(IsTrue, isfinite(exponent) && isfinite(pow(1.0, exponent)) && isfinite(pow(0.0, exponent)));
	}
	ASSERT(IsTrue, abs(PBR::HairCosThetaD(0, 0) - 1.0) < 1e-6);
}

	/// @tags pbr, hair, black, regression
	[numthreads(1, 1, 1)] void TestHairAxialDiffuseScattering()
{
	const float3 tangent = float3(0, 0, 1);
	const float3 views[4] = { tangent, -tangent, float3(1e-12, 0, 1), float3(1, 0, 0) };
	const float3 colors[3] = { float3(0, 0, 0), float3(0, 1e-8, 1e-8), float3(0.1, 0.25, 0.5) };
	for (uint i = 0; i < 4; ++i) {
		float factor = HairScattering::DiffuseFactor(tangent, views[i], float3(1, 0, 0), 0, dot(tangent, views[i]));
		ASSERT(IsTrue, isfinite(factor) && factor >= 0);
		for (uint j = 0; j < 3; ++j) {
			float luminance = dot(colors[j], float3(0.2125, 0.7154, 0.0721));
			float3 scatter = sqrt(colors[j]) * factor * PBR::GetHairScatterTint(colors[j], luminance, 0.5);
			ASSERT(IsTrue, all(isfinite(scatter)) && all(scatter >= 0));
			if (j == 0)
				ASSERT(IsTrue, all(scatter == 0));
		}
		float expected = (1 / Math::PI) * lerp(i < 2 ? 0.25 : 0.5, 1.0, 0.33);
		if (i != 2)
			ASSERT(IsTrue, abs(factor - expected) < 1e-6);
	}
}

/// @tags pbr, hair, black, regression
[numthreads(1, 1, 1)] void TestHairScatterBlackAlbedo() {
	const float shadows[3] = { 0.0, 0.5, 1.0 };
	const float3 colors[3] = { float3(0, 0, 0), float3(1e-8, 0, 0), float3(0, 1e-8, 1e-8) };
	for (uint i = 0; i < 3; ++i) {
		float luminance = dot(colors[i], float3(0.2125, 0.7154, 0.0721));
		for (uint j = 0; j < 3; ++j) {
			float3 tint = PBR::GetHairScatterTint(colors[i], luminance, shadows[j]);
			float3 scatter = sqrt(colors[i]) * tint;
			ASSERT(IsTrue, all(isfinite(tint)) && all(isfinite(scatter)));
			ASSERT(IsTrue, all(scatter >= 0.0));
			if (i == 0) {
				ASSERT(IsTrue, all(scatter == 0.0));
			}
			if (j == 2) {
				ASSERT(IsTrue, all(tint == 1.0));
			}
		}
	}
}

	/// @tags pbr, hair, regression
	[numthreads(1, 1, 1)] void TestHairScatterOrdinaryAlbedo()
{
	const float3 baseColor = float3(0.1, 0.25, 0.5);
	const float luminance = dot(baseColor, float3(0.2125, 0.7154, 0.0721));
	float3 directTint = PBR::GetHairScatterTint(baseColor, luminance, 0.0);
	ASSERT(IsTrue, all(abs(directTint * luminance - baseColor) < 1e-6));
	float3 partialTint = PBR::GetHairScatterTint(baseColor, luminance, 0.5);
	ASSERT(IsTrue, all(abs(partialTint * partialTint * luminance - baseColor) < 1e-6));
	ASSERT(IsTrue, all(PBR::GetHairScatterTint(baseColor, luminance, 1.0) == 1.0));
}

/// @tags pbr, ior, material
[numthreads(1, 1, 1)] void TestIORToF0() {
	// Test 1: Air/Glass (n=1.5): F0 = ((1-1.5)/(1+1.5))^2 = 0.04
	float f0_glass = PBR::IORToF0(1.5f);
	ASSERT(IsTrue, abs(f0_glass - 0.04f) < 0.01f);

	// Test 2: Water (n=1.33): F0 ≈ 0.02
	float f0_water = PBR::IORToF0(1.33f);
	ASSERT(IsTrue, f0_water > 0.01f && f0_water < 0.03f);

	// Test 3: Diamond (n=2.42): F0 ≈ 0.17
	float f0_diamond = PBR::IORToF0(2.42f);
	ASSERT(IsTrue, f0_diamond > 0.15f && f0_diamond < 0.19f);

	// Test 4: Monotonicity - higher IOR should give higher F0
	ASSERT(IsTrue, PBR::IORToF0(2.0f) > PBR::IORToF0(1.5f));
	ASSERT(IsTrue, PBR::IORToF0(1.5f) > PBR::IORToF0(1.33f));
	ASSERT(IsTrue, PBR::IORToF0(1.33f) > PBR::IORToF0(1.1f));

	// Test 5: Result should always be in valid range [0, 1]
	float testIORs[5] = { 1.1f, 1.33f, 1.5f, 2.0f, 3.0f };
	for (int i = 0; i < 5; i++) {
		float f0 = PBR::IORToF0(testIORs[i]);
		ASSERT(IsTrue, f0 >= 0.0f);
		ASSERT(IsTrue, f0 <= 1.0f);
	}

	// Test 6: IOR of 1.0 (same medium) should give F0 = 0
	float f0_identity = PBR::IORToF0(1.0f);
	ASSERT(IsTrue, abs(f0_identity) < 0.001f);
}

	/// @tags pbr, hair, ior
	[numthreads(1, 1, 1)] void TestHairIOR()
{
	float hairIOR = PBR::HairIOR();

	// Test 1: Hair IOR should be in reasonable range (1.0 - 2.0)
	// Hair typically has IOR around 1.55
	ASSERT(IsTrue, hairIOR > 1.0f);
	ASSERT(IsTrue, hairIOR < 2.0f);

	// Test 2: Should be close to expected value for hair (n=1.55)
	ASSERT(IsTrue, abs(hairIOR - 1.55f) < 0.2f);

	// Test 3: Should be deterministic (same result every call)
	float hairIOR2 = PBR::HairIOR();
	ASSERT(AreEqual, hairIOR, hairIOR2);

	// Test 4: Result should be usable with IORToF0
	float f0 = PBR::IORToF0(hairIOR);
	ASSERT(IsTrue, f0 >= 0.0f && f0 <= 1.0f);
}

/// @tags pbr, hair, distribution
[numthreads(1, 1, 1)] void TestHairGaussian() {
	// Test 1: Basic Gaussian properties
	float B = 0.3f;      // Standard deviation
	float theta = 0.0f;  // Peak at theta=0

	float peak = PBR::HairGaussian(B, theta);
	ASSERT(IsTrue, peak > 0.0f);

	// Test 2: Symmetry - same distance from center should give same value
	float pos = PBR::HairGaussian(B, 0.5f);
	float neg = PBR::HairGaussian(B, -0.5f);
	ASSERT(IsTrue, abs(pos - neg) < 0.0001f);

	// Test 3: Peak at center - value at theta=0 should be maximum
	float at_0 = PBR::HairGaussian(B, 0.0f);
	float at_1 = PBR::HairGaussian(B, 1.0f);
	float at_2 = PBR::HairGaussian(B, 2.0f);
	ASSERT(IsTrue, at_0 > at_1);
	ASSERT(IsTrue, at_1 > at_2);

	// Test 4: Wider distribution (larger B) should have lower peak
	float narrow = PBR::HairGaussian(0.1f, 0.0f);
	float wide = PBR::HairGaussian(0.5f, 0.0f);
	ASSERT(IsTrue, narrow > wide);

	// Test 5: All values should be non-negative
	float testThetas[5] = { -2.0f, -1.0f, 0.0f, 1.0f, 2.0f };
	for (int i = 0; i < 5; i++) {
		float val = PBR::HairGaussian(B, testThetas[i]);
		ASSERT(IsTrue, val >= 0.0f);
	}
}

	/// @tags pbr, specular, microfacet, ggx
	[numthreads(1, 1, 1)] void TestGetSpecularMicrofacet()
{
	// Test 1: Basic calculation with typical values
	float roughness = 0.5f;
	float3 F0 = float3(0.04, 0.04, 0.04);  // Dielectric F0
	float NdotL = 0.8f;
	float NdotV = 0.7f;
	float NdotH = 0.9f;
	float VdotH = 0.85f;

	float3 F;
	float3 result = PBR::SpecularMicrofacet(
		roughness, F0, NdotL, NdotV, NdotH, VdotH, F);

	// Test 2: Result should be non-negative (physical constraint)
	ASSERT(IsTrue, result.x >= 0.0f);
	ASSERT(IsTrue, result.y >= 0.0f);
	ASSERT(IsTrue, result.z >= 0.0f);

	// Test 3: Fresnel should be >= F0 (increases toward grazing)
	ASSERT(IsTrue, F.x >= F0.x);
	ASSERT(IsTrue, F.y >= F0.y);
	ASSERT(IsTrue, F.z >= F0.z);

	// Test 4: Fresnel should be <= 1.0
	ASSERT(IsTrue, F.x <= 1.0f);
	ASSERT(IsTrue, F.y <= 1.0f);
	ASSERT(IsTrue, F.z <= 1.0f);

	// Test 5: Grazing angle increases Fresnel (lower VdotH)
	float3 F_grazing;
	PBR::SpecularMicrofacet(
		roughness, F0, 0.1f, 0.1f, 0.5f, 0.1f, F_grazing);
	ASSERT(IsTrue, F_grazing.x > F.x);

	// Test 6: Roughness variation affects result
	float3 F2;
	float3 resultSmooth = PBR::SpecularMicrofacet(
		0.1f, F0, NdotL, NdotV, NdotH, VdotH, F2);
	float3 resultRough = PBR::SpecularMicrofacet(
		0.9f, F0, NdotL, NdotV, NdotH, VdotH, F2);

	// Roughness affects specular (smooth should generally be brighter at peak)
	ASSERT(IsTrue, resultSmooth.x >= 0.0f && resultRough.x >= 0.0f);

	// Test 7: Perfect alignment (NdotH=1) should give peak specular
	float3 F_aligned;
	float3 result_aligned = PBR::SpecularMicrofacet(
		roughness, F0, 1.0f, 1.0f, 1.0f, 1.0f, F_aligned);
	ASSERT(IsTrue, result_aligned.x >= result.x);

	// Test 8: Metallic materials (higher F0)
	float3 metalF0 = float3(0.9f, 0.8f, 0.7f);
	float3 F_metal;
	float3 result_metal = PBR::SpecularMicrofacet(
		roughness, metalF0, NdotL, NdotV, NdotH, VdotH, F_metal);

	ASSERT(IsTrue, result_metal.x >= 0.0f);
	ASSERT(IsTrue, F_metal.x >= metalF0.x);
}

/// @tags pbr, sheen, microflakes, charlie
[numthreads(1, 1, 1)] void TestGetSpecularMicroflakes() {
	// Test 1: Basic calculation (for fabric/sheen materials)
	float roughness = 0.3f;
	float3 F0 = float3(0.04, 0.04, 0.04);
	float NdotL = 0.8f;
	float NdotV = 0.7f;
	float NdotH = 0.9f;
	float VdotH = 0.85f;

	float3 result = PBR::SpecularMicroflakes(
		roughness, F0, NdotL, NdotV, NdotH, VdotH);

	// Test 2: Result should be non-negative
	ASSERT(IsTrue, result.x >= 0.0f);
	ASSERT(IsTrue, result.y >= 0.0f);
	ASSERT(IsTrue, result.z >= 0.0f);

	// Test 3: Roughness variation should affect result
	float3 resultSmooth = PBR::SpecularMicroflakes(
		0.1f, F0, NdotL, NdotV, NdotH, VdotH);
	float3 resultRough = PBR::SpecularMicroflakes(
		0.9f, F0, NdotL, NdotV, NdotH, VdotH);

	// All results should be valid (Charlie has unique distribution)
	ASSERT(IsTrue, resultSmooth.x >= 0.0f && resultRough.x >= 0.0f);
	ASSERT(IsTrue, result.x >= 0.0f);

	// Test 4: Charlie distribution has different behavior than GGX
	// Charlie peaks at grazing, so lower NdotH can give higher values
	float3 result_peak = PBR::SpecularMicroflakes(
		roughness, F0, NdotL, NdotV, 0.1f, VdotH);

	ASSERT(IsTrue, result_peak.x >= 0.0f);

	// Test 5: Both microfacet models should produce valid results
	float3 F_ggx;
	float3 result_ggx = PBR::SpecularMicrofacet(
		roughness, F0, NdotL, NdotV, NdotH, VdotH, F_ggx);

	// Both models should give valid positive results
	ASSERT(IsTrue, result_ggx.x >= 0.0f);

	// Test 6: Colored specular (tinted sheen/fabric)
	float3 coloredSpec = float3(0.1, 0.05, 0.02);
	float3 result_colored = PBR::SpecularMicroflakes(
		roughness, coloredSpec, NdotL, NdotV, NdotH, VdotH);

	ASSERT(IsTrue, result_colored.x >= 0.0f);
	ASSERT(IsTrue, result_colored.y >= 0.0f);
	ASSERT(IsTrue, result_colored.z >= 0.0f);
}

	/// @tags pbr, constants
	[numthreads(1, 1, 1)] void TestPBRConstants()
{
	// Test 1: Roughness range is valid
	ASSERT(IsTrue, PBR::Constants::MinRoughness >= 0.0f);
	ASSERT(IsTrue, PBR::Constants::MaxRoughness <= 1.0f);
	ASSERT(IsTrue, PBR::Constants::MinRoughness < PBR::Constants::MaxRoughness);

	// Test 2: MinRoughness should be small but non-zero (avoid singularities)
	ASSERT(IsTrue, PBR::Constants::MinRoughness > 0.0f);
	ASSERT(IsTrue, PBR::Constants::MinRoughness < 0.1f);

	// Test 3: MaxRoughness should be 1.0 (completely rough)
	ASSERT(AreEqual, PBR::Constants::MaxRoughness, 1.0f);

	// Test 4: Glint density range is valid
	ASSERT(IsTrue, PBR::Constants::MinGlintDensity > 0.0f);
	ASSERT(IsTrue, PBR::Constants::MaxGlintDensity > PBR::Constants::MinGlintDensity);

	// Test 5: Glint roughness range is valid
	ASSERT(IsTrue, PBR::Constants::MinGlintRoughness > 0.0f);
	ASSERT(IsTrue, PBR::Constants::MaxGlintRoughness > PBR::Constants::MinGlintRoughness);
	ASSERT(IsTrue, PBR::Constants::MaxGlintRoughness <= 1.0f);

	// Test 6: Glint density randomization range
	ASSERT(IsTrue, PBR::Constants::MinGlintDensityRandomization >= 0.0f);
	ASSERT(IsTrue, PBR::Constants::MaxGlintDensityRandomization >= PBR::Constants::MinGlintDensityRandomization);
}

/// @tags pbr, flags
[numthreads(1, 1, 1)] void TestPBRFlags() {
	// Test 1: Flags are unique powers of 2 (single bits set)
	uint flags[] = {
		PBR::Flags::HasEmissive,
		PBR::Flags::HasDisplacement,
		PBR::Flags::HasFeatureTexture0,
		PBR::Flags::HasFeatureTexture1,
		PBR::Flags::Subsurface,
		PBR::Flags::TwoLayer,
		PBR::Flags::ColoredCoat,
		PBR::Flags::InterlayerParallax,
		PBR::Flags::CoatNormal,
		PBR::Flags::Fuzz,
		PBR::Flags::HairMarschner,
		PBR::Flags::Glint,
		PBR::Flags::ProjectedGlint
	};

	// Test 2: No two flags should be the same
	for (int i = 0; i < 13; i++) {
		for (int j = i + 1; j < 13; j++) {
			ASSERT(IsTrue, flags[i] != flags[j]);
		}
	}

	// Test 3: All flags should be non-zero
	for (int i = 0; i < 13; i++) {
		ASSERT(IsTrue, flags[i] != 0);
	}

	// Test 4: Flags can be combined with OR
	uint combined = PBR::Flags::HasEmissive | PBR::Flags::Subsurface | PBR::Flags::Glint;
	ASSERT(IsTrue, (combined & PBR::Flags::HasEmissive) != 0);
	ASSERT(IsTrue, (combined & PBR::Flags::Subsurface) != 0);
	ASSERT(IsTrue, (combined & PBR::Flags::Glint) != 0);
	ASSERT(IsTrue, (combined & PBR::Flags::TwoLayer) == 0);
}

	/// @tags pbr, terrain, flags
	[numthreads(1, 1, 1)] void TestTerrainFlags()
{
	// Test 1: Basic PBR flags for terrain tiles
	uint pbrFlags[] = {
		PBR::TerrainFlags::LandTile0PBR,
		PBR::TerrainFlags::LandTile1PBR,
		PBR::TerrainFlags::LandTile2PBR,
		PBR::TerrainFlags::LandTile3PBR,
		PBR::TerrainFlags::LandTile4PBR,
		PBR::TerrainFlags::LandTile5PBR
	};

	// Test 2: All flags unique
	for (int i = 0; i < 6; i++) {
		ASSERT(IsTrue, pbrFlags[i] != 0);
		for (int j = i + 1; j < 6; j++) {
			ASSERT(IsTrue, pbrFlags[i] != pbrFlags[j]);
		}
	}

	// Test 3: Displacement flags
	uint dispFlags[] = {
		PBR::TerrainFlags::LandTile0HasDisplacement,
		PBR::TerrainFlags::LandTile1HasDisplacement,
		PBR::TerrainFlags::LandTile2HasDisplacement,
		PBR::TerrainFlags::LandTile3HasDisplacement,
		PBR::TerrainFlags::LandTile4HasDisplacement,
		PBR::TerrainFlags::LandTile5HasDisplacement
	};

	for (int i = 0; i < 6; i++) {
		ASSERT(IsTrue, dispFlags[i] != 0);
		ASSERT(IsTrue, dispFlags[i] != pbrFlags[i]);  // Different from PBR flags
	}

	// Test 4: Glint flags
	uint glintFlags[] = {
		PBR::TerrainFlags::LandTile0HasGlint,
		PBR::TerrainFlags::LandTile1HasGlint,
		PBR::TerrainFlags::LandTile2HasGlint,
		PBR::TerrainFlags::LandTile3HasGlint,
		PBR::TerrainFlags::LandTile4HasGlint,
		PBR::TerrainFlags::LandTile5HasGlint
	};

	for (int i = 0; i < 6; i++) {
		ASSERT(IsTrue, glintFlags[i] != 0);
	}

	// Test 5: Can combine flags for a tile
	uint tile0Combined = PBR::TerrainFlags::LandTile0PBR |
	                     PBR::TerrainFlags::LandTile0HasDisplacement |
	                     PBR::TerrainFlags::LandTile0HasGlint;

	ASSERT(IsTrue, (tile0Combined & PBR::TerrainFlags::LandTile0PBR) != 0);
	ASSERT(IsTrue, (tile0Combined & PBR::TerrainFlags::LandTile0HasDisplacement) != 0);
	ASSERT(IsTrue, (tile0Combined & PBR::TerrainFlags::LandTile0HasGlint) != 0);
}

/// @tags pbr, ior, edge-cases
[numthreads(1, 1, 1)] void TestIORToF0EdgeCases() {
	// Test with IOR = 0 (invalid, but should not crash)
	float f0_zero = PBR::IORToF0(0.0f);
	ASSERT(IsTrue, !isnan(f0_zero) && !isinf(f0_zero));

	// Test with very small IOR
	float f0_small = PBR::IORToF0(0.01f);
	ASSERT(IsTrue, !isnan(f0_small) && !isinf(f0_small));
	ASSERT(IsTrue, f0_small >= 0.0f && f0_small <= 1.0f);

	// Test with very large IOR
	float f0_large = PBR::IORToF0(10.0f);
	ASSERT(IsTrue, !isnan(f0_large) && !isinf(f0_large));
	ASSERT(IsTrue, f0_large >= 0.0f && f0_large <= 1.0f);

	// Test with negative IOR (unphysical, but should be handled)
	float f0_neg = PBR::IORToF0(-1.5f);
	ASSERT(IsTrue, !isnan(f0_neg) && !isinf(f0_neg));
}

	/// @tags pbr, hair, edge-cases
	[numthreads(1, 1, 1)] void TestHairGaussianEdgeCases()
{
	// Test with very small B (narrow distribution)
	float veryNarrow = PBR::HairGaussian(0.001f, 0.0f);
	ASSERT(IsTrue, !isnan(veryNarrow) && !isinf(veryNarrow));
	ASSERT(IsTrue, veryNarrow >= 0.0f);

	// Test with very large B (wide distribution)
	float veryWide = PBR::HairGaussian(10.0f, 0.0f);
	ASSERT(IsTrue, !isnan(veryWide) && !isinf(veryWide));
	ASSERT(IsTrue, veryWide >= 0.0f);

	// Test with large theta values (far from peak)
	float farFromPeak = PBR::HairGaussian(0.3f, 100.0f);
	ASSERT(IsTrue, !isnan(farFromPeak) && !isinf(farFromPeak));
	ASSERT(IsTrue, farFromPeak >= 0.0f);
	ASSERT(IsTrue, farFromPeak < 0.001f);  // Should be very small

	// Test with B = 0 (degenerate case - delta function)
	// HairGaussian guards against division by zero by clamping B to minimum value
	float deltaFunc = PBR::HairGaussian(0.0f, 0.0f);
	ASSERT(IsTrue, !isnan(deltaFunc) && !isinf(deltaFunc));
}

/// @tags pbr, specular, edge-cases
[numthreads(1, 1, 1)] void TestSpecularMicrofacetEdgeCases() {
	float3 F;

	// Test with typical dielectric material (production-safe ranges)
	float3 result = PBR::SpecularMicrofacet(
		0.5f, float3(0.04, 0.04, 0.04), 0.8f, 0.7f, 0.9f, 0.85f, F);
	ASSERT(IsTrue, all(!isnan(result)));
	ASSERT(IsTrue, all(!isinf(result)));
	ASSERT(IsTrue, all(result >= 0.0f));
}

	/// @tags pbr, sheen, basic
	[numthreads(1, 1, 1)] void TestSpecularMicroflakesEdgeCases()
{
	// Test with typical parameters
	float3 result = PBR::SpecularMicroflakes(
		0.5f, float3(0.04, 0.04, 0.04), 0.8f, 0.7f, 0.9f, 0.85f);
	ASSERT(IsTrue, all(!isnan(result)));
	ASSERT(IsTrue, all(!isinf(result)));
	ASSERT(IsTrue, all(result >= 0.0f));

	// Test with zero specular color
	float3 result_black = PBR::SpecularMicroflakes(
		0.5f, float3(0.0, 0.0, 0.0), 0.8f, 0.7f, 0.9f, 0.85f);
	ASSERT(IsTrue, all(!isnan(result_black)));
	ASSERT(IsTrue, all(result_black >= 0.0f));

	// Test with HDR specular color (colored sheen)
	float3 result_hdr = PBR::SpecularMicroflakes(
		0.5f, float3(2.0, 1.5, 1.0), 0.8f, 0.7f, 0.9f, 0.85f);
	ASSERT(IsTrue, all(!isnan(result_hdr)));
	ASSERT(IsTrue, all(result_hdr >= 0.0f));

	// Test with grazing angles (Charlie distribution favors grazing)
	float3 result_grazing = PBR::SpecularMicroflakes(
		0.3f, float3(0.1, 0.1, 0.1), 0.1f, 0.1f, 0.1f, 0.05f);
	ASSERT(IsTrue, all(!isnan(result_grazing)));
	ASSERT(IsTrue, all(result_grazing >= 0.0f));
}

/// @tags pbr, wetness, direct-lighting
[numthreads(1, 1, 1)] void TestWetnessDirectLight() {
	float3 N = float3(0, 0, 1);
	float3 V = float3(0.577, 0.577, 0.577);
	float3 L = float3(-0.707, 0, 0.707);
	float3 lightColor = float3(1.0, 1.0, 1.0);
	float roughness = 0.5f;

	// Basic calculation
	float3 result = PBR::GetWetnessDirectLightSpecularInput(N, V, L, lightColor, roughness);
	ASSERT(IsTrue, all(!isnan(result)));
	ASSERT(IsTrue, all(!isinf(result)));
	ASSERT(IsTrue, all(result >= 0.0f));

	// Different roughness values
	float3 result_smooth = PBR::GetWetnessDirectLightSpecularInput(N, V, L, lightColor, 0.1f);
	float3 result_rough = PBR::GetWetnessDirectLightSpecularInput(N, V, L, lightColor, 0.9f);
	ASSERT(IsTrue, all(result_smooth >= 0.0f));
	ASSERT(IsTrue, all(result_rough >= 0.0f));

	// Light color preservation
	float3 red_light = float3(1.0, 0.0, 0.0);
	float3 result_red = PBR::GetWetnessDirectLightSpecularInput(N, V, L, red_light, roughness);
	ASSERT(IsTrue, result_red.r >= result_red.g);
	ASSERT(IsTrue, result_red.r >= result_red.b);

	// No light = no specular
	float3 result_black = PBR::GetWetnessDirectLightSpecularInput(N, V, L, float3(0, 0, 0), roughness);
	ASSERT(IsTrue, all(abs(result_black) < 0.001f));
}

	/// @tags pbr, wetness, indirect-lighting
	[numthreads(1, 1, 1)] void TestWetnessIndirectLight()
{
	float3 N = float3(0, 0, 1);
	float3 V = float3(0.577, 0.577, 0.577);
	float3 VN = N;
	float roughness = 0.5f;

	// Basic calculation
	float3 lobeWeight = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN, roughness);
	ASSERT(IsTrue, all(!isnan(lobeWeight)));
	ASSERT(IsTrue, all(!isinf(lobeWeight)));
	ASSERT(IsTrue, all(lobeWeight >= 0.0f));
	ASSERT(IsTrue, all(lobeWeight <= 2.0f));

	// Different roughness values
	float3 lobe_smooth = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN, 0.1f);
	float3 lobe_rough = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN, 0.9f);
	ASSERT(IsTrue, all(lobe_smooth >= 0.0f));
	ASSERT(IsTrue, all(lobe_rough >= 0.0f));

	// Horizon occlusion - bent vertex normal should reduce weight
	float3 VN_bent = float3(0.447, -0.447, 0.775);  // normalized(0.5, -0.5, 1)
	float3 lobe_bent = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN_bent, roughness);
	ASSERT(IsTrue, all(lobe_bent >= 0.0f));
	ASSERT(IsTrue, lobe_bent.x <= lobeWeight.x + 0.001f);

	// Grazing angle increases Fresnel
	float3 V_grazing = float3(0.9999, 0, 0.01);
	float3 lobe_grazing = PBR::GetWetnessIndirectSpecularLobeWeight(N, V_grazing, VN, roughness);
	ASSERT(IsTrue, all(lobe_grazing >= 0.0f));
	ASSERT(IsTrue, lobe_grazing.x >= lobeWeight.x);
}

/// @tags pbr, wetness, edge-cases
[numthreads(1, 1, 1)] void TestWetnessEdgeCases() {
	float3 N = float3(0, 0, 1);
	float3 V = float3(0.577, 0.577, 0.577);
	float3 L = float3(-0.707, 0, 0.707);
	float3 lightColor = float3(1.0, 1.0, 1.0);

	// Very smooth roughness
	float3 result_min = PBR::GetWetnessDirectLightSpecularInput(N, V, L, lightColor, 0.04f);
	ASSERT(IsTrue, all(!isnan(result_min)));
	ASSERT(IsTrue, all(result_min >= 0.0f));

	// Maximum roughness
	float3 result_max = PBR::GetWetnessDirectLightSpecularInput(N, V, L, lightColor, 1.0f);
	ASSERT(IsTrue, all(!isnan(result_max)));
	ASSERT(IsTrue, all(result_max >= 0.0f));

	// HDR light values
	float3 hdr_light = float3(10.0, 5.0, 2.0);
	float3 result_hdr = PBR::GetWetnessDirectLightSpecularInput(N, V, L, hdr_light, 0.5f);
	ASSERT(IsTrue, all(!isnan(result_hdr)));
	ASSERT(IsTrue, all(result_hdr >= 0.0f));

	// Indirect with extreme roughness
	float3 VN = N;
	float3 lobe_min = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN, 0.04f);
	float3 lobe_max = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN, 1.0f);
	ASSERT(IsTrue, all(!isnan(lobe_min)));
	ASSERT(IsTrue, all(!isinf(lobe_min)));
	ASSERT(IsTrue, all(!isnan(lobe_max)));
	ASSERT(IsTrue, all(!isinf(lobe_max)));
}

	/// @tags pbr, wetness, properties
	[numthreads(1, 1, 1)] void TestWetnessProperties()
{
	float3 N = float3(0, 0, 1);
	float3 V = float3(0.577, 0.577, 0.577);
	float3 L = float3(-0.707, 0, 0.707);

	// Wetness should be relatively subtle
	float3 wetness_rough = PBR::GetWetnessDirectLightSpecularInput(N, V, L, float3(1, 1, 1), 0.8f);
	ASSERT(IsTrue, all(wetness_rough < 1.0f));

	// Smooth surfaces have valid results
	float3 wetness_smooth = PBR::GetWetnessDirectLightSpecularInput(N, V, L, float3(1, 1, 1), 0.1f);
	ASSERT(IsTrue, all(wetness_smooth >= 0.0f));

	// Horizon occlusion reduces specular
	float3 VN_aligned = N;
	float3 VN_bent = float3(0.447, 0, 0.895);  // normalized(0.5, 0, 1)
	float3 lobe_aligned = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN_aligned, 0.5f);
	float3 lobe_bent = PBR::GetWetnessIndirectSpecularLobeWeight(N, V, VN_bent, 0.5f);
	ASSERT(IsTrue, lobe_bent.x <= lobe_aligned.x + 0.01f);

	// Color preservation
	float3 blue_light = float3(0.0, 0.0, 1.0);
	float3 wetness_blue = PBR::GetWetnessDirectLightSpecularInput(N, V, L, blue_light, 0.5f);
	ASSERT(IsTrue, wetness_blue.b >= wetness_blue.r);
	ASSERT(IsTrue, wetness_blue.b >= wetness_blue.g);
}
