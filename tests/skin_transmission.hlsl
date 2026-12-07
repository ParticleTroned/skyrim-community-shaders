#define CS_SKIN_SHADING
#include "Skin/Skin.hlsli"

RWTexture2D<float4> Output : register(u0);

[numthreads(4, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	float thickness = id.x / 3.0;
	float3 profile = 0;
	SharedData::SkinData skinData = Skin::GetSkinData();
	if (Skin::IsEnabled() && skinData.sssParams.w > 0 && skinData.sssParams.x > 0)
		profile = Skin::GetTransmissionProfile(thickness);
	Output[uint2(id.x, 0)] = float4(profile, 1);
	Output[uint2(id.x, 1)] = float4(Skin::SSSSTransmittanceProfile(0, skinData.sssParams.y, 1), 1);
	Output[uint2(id.x, 2)] = float4(Skin::SSSSTransmittanceProfile(0, skinData.sssParams.y, thickness), 1);
}
