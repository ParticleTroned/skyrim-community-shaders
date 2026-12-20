#define main LightingMain
#include "Lighting.hlsl"
#undef main

RWStructuredBuffer<float4> Results : register(u0);

[numthreads(64, 1, 1)] void CheckSmoothHighlights(uint3 id : SV_DispatchThreadID) {
	const float roughnesses[8] = { 0.0, 0.001, 0.005, 0.00890625, 0.01, 0.02, 0.04, 1.0 };
	float roughness = roughnesses[id.x % 8];
	float NdotH = 1.0 - float((id.x / 8) % 32) * exp2(-24.0);
	float distribution = BRDF::D_GGX(roughness, NdotH);
	float3 normal = float3(0, 0, 1);
#if defined(TRUE_PBR)
	DirectContext context = CreateDirectLightingContext(normal, normal, normal, normal, normal, normal, normal, 1.0.xxx, 1, 1);
#else
	DirectContext context = CreateDirectLightingContext(normal, normal, normal, normal, 1.0.xxx, 1, 1);
#endif
	WetnessDirectLightingParams params = (WetnessDirectLightingParams)0;
	params.wetnessF0 = 0.02;
	params.wetnessFScale = params.lightColorScale = params.NdotV = 1.0;
	DirectLightingOutput output = (DirectLightingOutput)0;
	output.specular = 0.125.xxx;
	EvaluateWetnessLighting(normal, context, roughness, params, output);
	float3 radiance = id.x < 512 ? output.specular : Color::SkyrimGammaToLinear(output.specular);
	Results[id.x * 3] = float4(distribution, Wetterness::GetPointLightDistribution(roughness, NdotH), roughness, NdotH);
	Results[id.x * 3 + 1] = float4(SanitizeSceneColor(radiance * float3(1, -0.5, 0.25)), radiance.x);
	const uint invalidBits[4] = { 0x7F800000u, 0xFF800000u, 0x7FC00001u, 0xFFC00001u };
	float bad = asfloat(invalidBits[id.x % 4]);
	Results[id.x * 3 + 2] = float4(SanitizeFloat3(float3(1, bad, 2)).xy,
		SanitizeFloat3(radiance).x, SanitizeSceneColor(SanitizeFloat3(radiance) * 1e-6).x);
}
