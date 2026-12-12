#include "../package/Shaders/Common/LodObjectSampling.hlsli"

Texture2D<float4> Material : register(t0);
SamplerState MaterialSampler : register(s0);
cbuffer TestInput : register(b0)
{
	float Bias;
};

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
	float2 uv = float2((id << 1) & 2, id & 2);
	return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 PSMain(float4 pixel : SV_Position) : SV_Target
{
	float2 uv = pixel.xy / 4.0;
	float stableLevel = 2.0 + max(Bias, 0.0);
	float nativeLevel = 2.0 + Bias;
	float4 color = LodObjectSampling::SampleColor(Material, MaterialSampler, uv, Bias);
	float4 normal = LodObjectSampling::SampleNormal(Material, MaterialSampler, uv, Bias);
	float4 expectedColor = Material.SampleLevel(MaterialSampler, uv, stableLevel);
	expectedColor.a = Material.SampleLevel(MaterialSampler, uv, nativeLevel).a;
	float4 expectedNormal = Material.SampleLevel(MaterialSampler, uv, stableLevel);
	return abs(color - expectedColor) + abs(normal - expectedNormal);
}

float4 PSColorOnly(float4 pixel : SV_Position) : SV_Target
{
	return float4(LodObjectSampling::SampleColor(Material, MaterialSampler, pixel.xy / 4.0, Bias).rgb, 1.0);
}
