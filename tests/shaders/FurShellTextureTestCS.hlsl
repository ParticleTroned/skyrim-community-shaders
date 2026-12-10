#include "Common/SharedData.hlsli"
#include "FurShells/FurShells.hlsli"

RWStructuredBuffer<float4> Result : register(u0);

[numthreads(4, 4, 1)] void main(uint3 id : SV_DispatchThreadID) {
	float4 sample = FurShells::TexShell.Load(int3(id.xy, 0));
	Result[id.y * 4 + id.x] = float4(FurShells::GetStrandAlpha(sample), sample.r, sample.g, sample.a);
}
