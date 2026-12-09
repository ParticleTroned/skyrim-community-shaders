#include "Common/Math.hlsli"
#include "GrassOptimizations/GrassBatch.hlsli"

struct Input
{
	float4 a: TEXCOORD4;
	float4 b: TEXCOORD5;
	float4 c: TEXCOORD6;
	float4 d: TEXCOORD7;
	uint instanceId: SV_InstanceID;
};

struct Output
{
	float4 a: TEXCOORD0;
	float4 b: TEXCOORD1;
	float4 c: TEXCOORD2;
	float4 d: TEXCOORD3;
	uint4 extra: TEXCOORD4;
};

Output main(Input input)
{
	LoadGrassBatchInstance(input.instanceId, input.a, input.b, input.c, input.d);
	Output output;
	output.a = input.a;
	output.b = input.b;
	output.c = input.c;
	output.d = input.d;
	output.extra = GrassBatchEnabled ? uint4(GrassLoadedExtra.sliceIndex, asuint(GrassLoadedExtra.fade), asuint(GrassLoadedExtra.wind)) : 0;
	return output;
}
