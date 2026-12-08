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
		int nearest = rayMinor + (int)floor((minorLightFraction - rayMinor) * threadStep / majorDistance + 0.5);

		ownedOffset = 0;
		bool ownsTexel = false;
		[unroll] for (int candidate = -1; candidate <= 1; candidate++)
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
