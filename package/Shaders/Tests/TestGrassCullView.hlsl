#define GRASS_CULL_BATCH
#define GRASS_SHARED_CULL_VIEW
#include "GrassOptimizations/GrassCullingInputs.hlsli"

RWByteAddressBuffer Output : register(u0);

[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	LoadGrassBucket(id.x);
	uint address = id.x * 624;
	Output.Store4(address, uint4(Bucket.DispatchStart, Bucket.RecordBase, Bucket.OutputBase, Bucket.ArgsBase));
	Output.Store4(address + 16, uint4(Bucket.InstanceCount, Bucket.SliceCount, Bucket.Capacity, Bucket.SliceOffset));
	Output.Store4(address + 32, asuint(Bucket.RepresentativeOrigin));
	Output.Store4(address + 48, asuint(Bucket.ModelBound));
	Output.Store4(address + 64, Bucket.IndexCounts);
	Output.Store4(address + 80, asuint(Bucket.MeshWeights));
	Output.Store3(address + 96, asuint(float3(Bucket.QualityRadius, Bucket.FarCoverage, Bucket.AlphaThreshold)));
	Output.Store(address + 108, Bucket.Flags);
	[unroll] for (uint eye = 0; eye < 2; ++eye)
		[unroll] for (uint row = 0; row < 4; ++row)
	{
		Output.Store4(address + 112 + eye * 64 + row * 16, asuint(Bucket.geometry.WorldViewProj[eye][row]));
		Output.Store4(address + 240 + eye * 64 + row * 16, asuint(Bucket.geometry.World[eye][row]));
	}
	Output.Store4(address + 368, asuint(float4(Bucket.geometry.WindVector, Bucket.geometry.WindTimer)));
	Output.Store4(address + 384, asuint(float4(Bucket.geometry.ScaleMask, Bucket.geometry.PreviousWindTimer)));
	Output.Store4(address + 400, asuint(float4(Bucket.geometry.AlphaParam1, Bucket.geometry.AlphaParam2, Bucket.geometry.ProjectionAsymptote)));
	[unroll] for (uint plane = 0; plane < 12; ++plane)
		Output.Store4(address + 416 + plane * 16, asuint(Bucket.frustum.CullingPlanes[plane]));
	Output.Store4(address + 608, uint4(Bucket.frustum.CullingPlanesValid, Bucket.frustum.ProjectionModes, Bucket.frustum.CullingPlanesPadding));
}
