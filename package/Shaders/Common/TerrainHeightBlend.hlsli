#ifndef TERRAIN_HEIGHT_BLEND_INCLUDED
#define TERRAIN_HEIGHT_BLEND_INCLUDED

namespace TerrainHeightBlend
{
	float TerrainWeightedHeightSum(float heights[6], float weights[6])
	{
		float totalHeight = 0;
		[unroll] for (int i = 0; i < 6; i++)
		{
			totalHeight += heights[i] * weights[i];
		}
		return totalHeight;
	}

	// Normalize landscape weights; if heightBlend > 1, sharpen by height.
	// Sharpening is skipped when all heights are nearly equal, so pow() is not applied to
	// vertex weights alone (which hardens triangle borders).
	void ProcessTerrainHeightWeights(float heightBlend, float4 w1, float2 w2, float heights[6], inout float weights[6], out float totalHeight)
	{
		totalHeight = 0.0;
		weights[0] = w1.x;
		weights[1] = w1.y;
		weights[2] = w1.z;
		weights[3] = w1.w;
		weights[4] = w2.x;
		weights[5] = w2.y;

		float wsum = 0;
		[unroll] for (int j = 0; j < 6; j++)
		{
			wsum += weights[j];
		}
		float invwsum = rcp(max(wsum, 1e-6));
		[unroll] for (int k = 0; k < 6; k++)
		{
			weights[k] *= invwsum;
		}

		bool sharpen = heightBlend > 1.0;
		[branch] if (sharpen)
		{
			float hMin = heights[0];
			float hMax = heights[0];
			[unroll] for (int hi = 1; hi < 6; hi++)
			{
				hMin = min(hMin, heights[hi]);
				hMax = max(hMax, heights[hi]);
			}
			sharpen = (hMax - hMin) > 1e-3;
		}

		[branch] if (sharpen)
		{
			// pow(w * heightBlend^(8.0 * h), heightBlend)
			// = exp2(heightBlend * (log2(w) + 8.0 * h * log2(heightBlend)))
			float clampedHeightBlend = max(abs(heightBlend), 0.0001);
			float logHeightBlend = log2(clampedHeightBlend);
			[unroll] for (int hbIdx = 0; hbIdx < 6; hbIdx++)
			{
				float logWeight = log2(abs(weights[hbIdx])) + (8.0 * heights[hbIdx]) * logHeightBlend;
				weights[hbIdx] = min(100, exp2(clampedHeightBlend * logWeight));
			}

			wsum = 0;
			[unroll] for (int k = 0; k < 6; k++)
			{
				wsum += weights[k];
			}
			invwsum = rcp(max(wsum, 1e-6));
			[unroll] for (int l = 0; l < 6; l++)
			{
				weights[l] *= invwsum;
			}
		}

		[unroll] for (int t = 0; t < 6; t++)
		{
			totalHeight += heights[t] * weights[t];
		}
	}

}
#endif
