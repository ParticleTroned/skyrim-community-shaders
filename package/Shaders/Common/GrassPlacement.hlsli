#ifndef GRASS_PLACEMENT_HLSLI
#define GRASS_PLACEMENT_HLSLI

#ifdef ADAPTIVE_BALANCE
cbuffer GrassPlacement : register(b10)
{
	float2 GrassPlacementOffsets;
	float2 GrassPlacementPadding;
};
#endif

float2 GetGrassPlacementOffsets(uint instanceID, out float3 batchOffset)
{
	batchOffset = 0;
#ifdef ADAPTIVE_BALANCE
	float2 offsets = GrassPlacementOffsets;
#else
	float2 offsets = 0;
#endif
#ifdef GRASS_OPTIMIZATIONS
	[branch] if (GrassBatchEnabled)
	{
		// Native draws may bind textures at these slots, so keep both buffer reads guarded.
		GrassInstanceSlice slice = GrassInstanceSlices[GrassInstanceExtras[GrassBatchBase + instanceID].sliceIndex];
		// The current translation is already part of the batch origin.
		offsets = float2(0, slice.previousPlacementDelta);
		batchOffset = slice.originFade.xyz - GrassBatchOrigin.xyz;
	}
#endif
	return offsets;
}
#endif
