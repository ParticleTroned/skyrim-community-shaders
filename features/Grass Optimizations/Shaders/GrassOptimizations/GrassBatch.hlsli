#ifndef GRASS_BATCH_HLSLI
#define GRASS_BATCH_HLSLI

#include "GrassOptimizations/GrassInstance.hlsli"

cbuffer GrassBatch : register(b9)
{
	uint GrassBatchEnabled;  // Bits select batching, far lighting, compact sources and packed survivors.
	uint GrassBatchEye;
	uint GrassBatchBase;
	float GrassBatchCollisionDistance;
	float4 GrassBatchOrigin;
	float GrassBatchCanopyHeight;
	float3 GrassBatchPadding;
};

ByteAddressBuffer GrassInstanceExtras : register(t2);
ByteAddressBuffer GrassSourceRecords : register(t3);
StructuredBuffer<float> GrassTextureNormalLength : register(t4);
StructuredBuffer<GrassInstanceSlice> GrassInstanceSlices : register(t5);

float GetGrassBatchTextureNormalLength()
{
	float normalLength = 0;
	[branch] if (GrassBatchEnabled) normalLength = GrassTextureNormalLength[0];
	return normalLength;
}

static GrassInstanceExtra GrassLoadedExtra;

void LoadGrassBatchInstance(uint instanceId, inout float4 data1, inout float4 data2, inout float4 data3, inout float4 data4)
{
	[branch] if (GrassBatchEnabled)
	{
		GrassLoadedExtra = LoadGrassExtra(GrassInstanceExtras, GrassBatchBase + instanceId, (GrassBatchEnabled & 8u) != 0);
		uint address = uint(data1.x) * 16;
		uint seed;
		LoadGrassInstance(GrassSourceRecords, address, (GrassBatchEnabled & 4u) != 0, data1, data2, data3, data4, seed);
	}
}

float GetGrassBatchFade(uint instanceId)
{
	return abs(GrassLoadedExtra.fade);
}

float GetGrassBatchShading(uint instanceId)
{
	// Negative values select cheaper shading; -2 is reserved for far billboards.
	return (GrassBatchEnabled & 2u) ? -2 : (GrassLoadedExtra.fade < 0 ? -1 : 0);
}

#endif
