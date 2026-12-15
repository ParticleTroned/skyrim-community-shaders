#define main ProductionLightingMain
#include "Lighting.hlsl"
#undef main

cbuffer Probe : register(b12)
{
	float4 ProbeControls;
	float4 ProbeNormal;
}

// Rows enumerate authored materials; columns move the view across a plane.
float4 main(float4 position : SV_Position) : SV_Target0
{
	const float roughnesses[8] = { 0.01, 0.02, 0.05, 0.1, 0.25, 0.5, 0.8, 1 };
	const float fuzzRoughnesses[10] = { -1, 0, 0.001, 0.01, 0.02, 0.1, 0.25, 0.5, 0.8, 1 };
	const float weights[3] = { 0, 0.5, 1 };
	const float alphas[4] = { 0, 0.001, 0.1, 1 };
	uint row = uint(position.y);
	uint ri = row % 8;
	row /= 8;
	uint fi = row % 10;
	row /= 10;
	uint wi = row % 3;
	row /= 3;
	uint ai = row;
	float angle = ((position.x - 0.5) / 256.0 * 2 - 1) * (Math::PI * 0.5 - 0.00001);

	MaterialProperties material = (MaterialProperties)0;
	material.BaseColor = float3(0.15, 0.65, 1);
	material.F0 = 0.04;
	material.AO = 1;
	material.Roughness = clamp(roughnesses[ri], PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
	material.FuzzColor = float3(0.15, 0.65, 1);
	material.FuzzWeight = weights[wi];
	material.FuzzRoughness = fuzzRoughnesses[fi];

	float3 normal = ProbeNormal.xyz;
	float3 view = float3(sin(angle), 0, cos(angle));
	float3 lightDirection = float3(sin(ProbeControls.x), 0.1, cos(ProbeControls.x));
	DirectContext context = CreateDirectLightingContext(normal, normal, normal, view, view, lightDirection, lightDirection, 1, 1, 1);
	PBR::PrepareDirectEnergyCompensation(material, context);
	DirectLightingOutput light;
	PBR::GetDirectLightInput(light, context, material, float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1), 0);
	IndirectContext indirect = CreateIndirectLightingContext(normal, normal, view);
	IndirectLobeWeights lobes;
	PBR::GetIndirectLobeWeights(lobes, indirect, material);

	PS_INPUT input = (PS_INPUT)0;
	input.Position = position;
	input.Color = 1;
	float alpha = EvaluateMaterialAlpha(input, alphas[ai], 0, false);
	if (ProbeControls.w != 0)
		alpha = 1;  // Deliberate positive control for the detector.
	float3 radiance = light.diffuse * material.BaseColor + light.specular;
	radiance += (lobes.diffuse + lobes.specular) * 0.1;
	radiance += Color::Glowmap(float3(0.01, 0.1, 0.2)) * ProbeControls.z;
	return float4(radiance, alpha);
}
