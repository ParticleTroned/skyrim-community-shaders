// Copyright 2023 Sony Interactive Entertainment.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#ifndef SHADOW_RAY_OWNERSHIP_HLSLI
#define SHADOW_RAY_OWNERSHIP_HLSLI

namespace BendShadow
{
	static const int kOwnedTexelCandidateRadius = 1;

	int NearestOwnedMinor(int rayMinor, float minorLightFraction, float threadStep, float majorDistance)
	{
		return rayMinor + (int)floor((minorLightFraction - rayMinor) * threadStep / majorDistance + 0.5);
	}

	/** @brief Bounds every ownership candidate in a ray's group, including unowned candidates. */
	void OwnedTexelBounds(int2 ray, float2 lightFraction, bool majorAxisX, float majorDistance,
		int lastThreadStep, out int2 minimum, out int2 maximum)
	{
		int rayMinor = majorAxisX ? ray.y : ray.x;
		int rayMajor = majorAxisX ? ray.x : ray.y;
		float minorLightFraction = majorAxisX ? lightFraction.y : lightFraction.x;
		// Rows and nearest minor candidates are monotone in the thread step.
		int lastMinor = NearestOwnedMinor(rayMinor, minorLightFraction, (float)lastThreadStep, majorDistance);
		int lastRow = rayMajor - sign(rayMajor) * lastThreadStep;
		int2 rows = int2(min(rayMajor, lastRow), max(rayMajor, lastRow));
		int2 minors = int2(min(rayMinor, lastMinor) - kOwnedTexelCandidateRadius,
			max(rayMinor, lastMinor) + kOwnedTexelCandidateRadius);
		minimum = majorAxisX ? int2(rows.x, minors.x) : int2(minors.x, rows.x);
		maximum = majorAxisX ? int2(rows.y, minors.y) : int2(minors.y, rows.y);
	}

	/** @brief Selects the texel owned by this ray, relative to floor(light position).
	 * Pixel and major-axis distances must be positive, as produced by the dispatch rings. */
	bool FindOwnedTexel(int2 ray, float2 lightFraction, bool majorAxisX, float threadStep,
		float pixelDistance, float majorDistance, out int2 ownedOffset)
	{
		int rayMinor = majorAxisX ? ray.y : ray.x;
		int rayMajor = majorAxisX ? ray.x : ray.y;
		int row = rayMajor - sign(rayMajor) * (int)threadStep;
		float minorLightFraction = majorAxisX ? lightFraction.y : lightFraction.x;
		float convergence = threadStep / pixelDistance;
		int nearest = NearestOwnedMinor(rayMinor, minorLightFraction, threadStep, majorDistance);

		ownedOffset = 0;
		bool ownsTexel = false;
		[unroll] for (int candidate = -kOwnedTexelCandidateRadius; candidate <= kOwnedTexelCandidateRadius; candidate++)
		{
			int minor = nearest + candidate;
			int owner = minor + (int)floor((minor - minorLightFraction) * convergence + 0.5);
			// The terminal diagonal ray also owns texels up to the shared axis boundary.
			if (abs(ray.x) == abs(ray.y))
				owner = rayMinor > 0 ? min(owner, rayMinor) : max(owner, rayMinor);
			int2 offset = majorAxisX ? int2(row, minor) : int2(minor, row);
			if (owner == rayMinor && (abs(offset.x) > abs(offset.y)) == majorAxisX) {
				ownedOffset = offset;
				ownsTexel = true;
			}
		}
		return ownsTexel;
	}
}

#endif
