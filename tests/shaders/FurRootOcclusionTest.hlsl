#include "Common/SharedData.hlsli"
#include "FurShells/FurShells.hlsli"

cbuffer Cases : register(b0)
{
	float2 TexelOrigin;
	float2 TexelStep;
	float2 DepthGradient;
	float RootSign;
	uint Eye;
	float2 TextureSize;
	uint Perspective;
};

float4 main(float4 position : SV_Position) : SV_Target
{
	float2 texel = TexelOrigin + position.xy * TexelStep;
	float2 uv = texel / (TextureSize * FrameBuffer::DynamicResolutionParams1.xy);
#ifdef VR
	uv.x = uv.x * 2.0 - Eye;
#endif
	float depth = RootSign * (Perspective ? rcp(0.04 + dot(texel, DepthGradient)) : 100.0 + dot(texel, DepthGradient));
	float4 root = float4((uv * 2.0 - 1.0) * float2(1.0, -1.0) * depth, 0, depth);
	return float4(FurShells::IsRootCovered(root, Eye) ? 1.0 : 0.0, 0, 0, 1);
}
