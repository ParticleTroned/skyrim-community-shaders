#define SKYLIGHTING_PROBE_REGISTER t0
#define SKYLIGHTING_SHADOW_VIS
#include "Skylighting/Skylighting.hlsli"

RWTexture2D<float4> Results : register(u0);

[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	const float2 locations[8] = {
		float2(0, 0), float2(0, 0.449), float2(0, 0.451), float2(0, 0.49),
		float2(0, 0.6), float2(0, -0.6), float2(0.6, 0.6), float2(0.475, 0.6)
	};
	float3 position = SharedData::skylightingSettings.PosOffset.xyz +
	                  float3(locations[id.x].x, 0, locations[id.x].y) * Skylighting::GetArraySize(SharedData::skylightingSettings);
	const float3 normal = float3(0, 1, 0);
	Skylighting::ShadowedSample sampled = Skylighting::SampleWithShadow(position, normal);
	float fade = Skylighting::GetHorizontalFadeOutFactor(position);
	sh2 specular = Skylighting::SampleSpecular(sampled.Probe, position, normal, fade);
	Results[id.xy] = float4(
		Skylighting::EvaluateDiffuse(sampled.Probe, normal, Skylighting::GetFadeOutFactor(position)),
		Skylighting::EvaluateVisibility(specular, fade), sampled.Visibility, fade);
}
