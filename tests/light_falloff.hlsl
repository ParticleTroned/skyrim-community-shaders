#include "Common/LightAttenuation.hlsli"
namespace LightLimitFix
{
#include "../../features/Light Limit Fix/Shaders/LightLimitFix/Common.hlsli"
}
#include "../../features/Inverse Square Lighting/Shaders/InverseSquareLighting/InverseSquareLighting.hlsli"

cbuffer Samples : register(b0)
{
	float4 colors[8];
	uint4 lightParameters;
	float4 geometryParameters;
};
RWTexture2D<float4> Result : register(u0);

[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	LightLimitFix::Light light = (LightLimitFix::Light)0;
	light.radius = geometryParameters.x;
	light.invRadius = geometryParameters.y;
	light.sizeBias = geometryParameters.z;
	light.fadeZone = geometryParameters.w;
	light.lightFlags = lightParameters.x;
	float attenuation = colors[id.x].x;
	Result[id.xy] = float4(LightAttenuation::LegacyFalloff(attenuation, light.lightFlags),
		InverseSquareLighting::GetAttenuation(colors[id.x].y, light), attenuation, 1);
}
