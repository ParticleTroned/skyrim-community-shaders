#ifndef TERRAIN_PATCH_SURFACE_INCLUDED
#define TERRAIN_PATCH_SURFACE_INCLUDED

void TerrainPreparePatchSurface(InputPatch<TerrainControlPoint, 4> patch, inout TerrainFactors factors)
{
	const float2 minimum = min(patch[0].Position.xy, patch[3].Position.xy);
	factors.SurfaceCell = clamp(round((minimum + 2048.0) / 128.0), 0.0, 31.0);
	TerrainLoadSamples((int2)factors.SurfaceCell, factors.SurfaceRows, factors.PreviousSurfaceRows);
}

void TerrainPatchSamples(TerrainFactors factors, int2 cell, out float4 samples[4], out float4 previousSamples[4])
{
	// Upper edges retain the canonical neighbouring cell, including its limiter branches.
	[branch] if (all(cell == (int2)factors.SurfaceCell))
	{
		[unroll] for (uint row = 0; row < 4; ++row)
		{
			samples[row] = factors.SurfaceRows[row];
			previousSamples[row] = factors.PreviousSurfaceRows[row];
		}
	}
	else
	{
		TerrainLoadSamples(cell, samples, previousSamples);
	}
}

#endif
