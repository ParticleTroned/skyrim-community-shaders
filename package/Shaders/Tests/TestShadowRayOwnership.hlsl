#include "/Shaders/ScreenSpaceShadows/ShadowRayOwnership.hlsli"
#include "/Test/STF/ShaderTestFramework.hlsli"

/// @tags shadows, ownership, regression
[numthreads(1, 1, 1)] void TestShadowTexelHasOneOwner() {
	const float2 fractions[3] = { float2(0, 0), float2(-0.5, -0.5), float2(0.49, -0.49) };
	const int steps[3] = { 0, 31, 63 };
	for (int f = 0; f < 3; ++f) {
		for (int s = 0; s < 3; ++s) {
			int row = 64 - steps[s];
			const int2 targets[5] = { int2(row, 0), int2(0, row), int2(-row, row), int2(row, -row), int2(-row, -row) };
			for (int t = 0; t < 5; ++t) {
				uint owners = 0;
				for (int side = 0; side < 4; ++side) {
					for (int minor = -64; minor <= 64; ++minor) {
						bool majorX = side < 2;
						if (majorX && abs(minor) == 64)
							continue;
						int major = (side & 1) ? -64 : 64;
						int2 ray = majorX ? int2(major, minor) : int2(minor, major);
						float fraction = majorX ? fractions[f].x : fractions[f].y;
						float majorDistance = 64 + (major > 0 ? -fraction : fraction);
						int2 owned;
						bool owns = BendShadow::FindOwnedTexel(ray, fractions[f], majorX, steps[s],
							majorDistance - steps[s], majorDistance, owned);
						if (owns && all(owned == targets[t]))
							++owners;
					}
				}
				ASSERT(IsTrue, owners == 1);
			}
		}
	}
}
