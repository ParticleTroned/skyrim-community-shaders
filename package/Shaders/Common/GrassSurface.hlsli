#ifndef CSX_GRASS_SURFACE_HLSLI
#define CSX_GRASS_SURFACE_HLSLI

#include "Common/BRDF.hlsli"
#include "Common/Shading.hlsli"

namespace GrassSurface
{
	float3 ViewNormal(float3 N, float3 V)
	{
		return dot(N, V) < 0 ? -N : N;
	}

	// Evaluate derivatives before per-pixel rejection or detail branches.
	float3 FaceNormal(float3 position, float3 V, float3 fallback)
	{
		return ViewNormal(SafeNormalizeLighting(cross(ddx(position), ddy(position)), fallback, 1e-12), V);
	}

	float CanopyVisibility(float height)
	{
		return 1 - SharedData::grassLightingSettings.CanopyOcclusion * (1 - saturate(height));
	}

	float3 BlendClumpNormal(float3 blade, float3 clump)
	{
		float3 bend = clump - blade * dot(blade, clump);
		return SafeNormalizeLighting(blade + bend * SharedData::grassLightingSettings.ClumpShading, blade);
	}

	float ClumpVisibility(float3 clump, float3 L)
	{
		return lerp(1, saturate(dot(clump, L) * 0.5 + 0.5), SharedData::grassLightingSettings.ClumpShading);
	}

	float BackVisibility(float3 face, float3 L)
	{
		return 1 - saturate(4 * dot(face, L));
	}

	float3 EncodeEnergy(float3 value, bool pbr)
	{
		return pbr ? Color::LinearToPBRMaterial(value) : value;
	}

	float3 DecodeEnergy(float3 value, bool pbr)
	{
		return pbr ? Color::PBRMaterialToLinear(value) : value;
	}

	struct Surface
	{
		float3 reflection;
		float3 frontTransmission;
		float3 backTransmission;
		float3 shineThrough;
		float3 specularAlbedo;
		float opacity;
	};

	Surface CreateSurface(float3 albedo, float3 scattering, float opacity, float balance, bool pbr)
	{
		Surface result = (Surface)0;
		result.opacity = saturate(opacity);
		float share = 1 - result.opacity;
		float3 weights = float3(share * (1 - saturate(balance)), share * saturate(balance), result.opacity);
		float3 litFace = EncodeEnergy(weights.z * DecodeEnergy(albedo, pbr) + weights.x * DecodeEnergy(scattering, pbr), pbr);
		weights = EncodeEnergy(weights, pbr);
		result.reflection = albedo * weights.z;
		result.frontTransmission = saturate(litFace - result.reflection);
		result.backTransmission = saturate(scattering * weights.y);
		result.shineThrough = albedo * EncodeEnergy(share.xxx, pbr);
		return result;
	}

	void DirectScattering(Surface surface, float3 irradiance, float NdotL, float wrap,
		float reflectionShadow, float transmissionShadow, float backVisibility, out float3 reflection, out float3 transmission)
	{
		float normalization = rcp((1 + wrap) * (1 + wrap));
		float2 cosines = saturate(float2(NdotL + wrap, wrap - NdotL) * normalization);
		reflection = surface.reflection * cosines.x * irradiance * reflectionShadow;
		transmission = saturate(surface.shineThrough + surface.backTransmission) * cosines.y * irradiance * transmissionShadow * backVisibility;
		transmission += surface.frontTransmission * saturate(NdotL) * irradiance * transmissionShadow;
	}

	float3 TransmissionAmbient(float3 weight, float3 N, float3 position, float vertexAO, float opacity, out float3 ambient
#if defined(SKYLIGHTING)
		,
		sh2 probe
#endif
	)
	{
		ambient = Color::Ambient(max(0, SharedData::GetAmbient(N)));
#if defined(SKYLIGHTING)
		float visibility = !Skylighting::IsEnabled() || SharedData::InInterior ? 1 : saturate(Skylighting::EvaluateDiffuse(probe, N, Skylighting::GetFadeOutFactor(position)) / max(vertexAO, EPSILON_DIVISION));
		visibility = lerp(1 - saturate(opacity), 1, visibility);
#endif
#if defined(IBL)
		if (SharedData::iblSettings.EnableIBL) {
#	if defined(SKYLIGHTING)
			ambient = ImageBasedLighting::GetDiffuseIBLOccluded(ambient, -N, visibility);
#	else
			ambient = ImageBasedLighting::GetDiffuseIBL(ambient, -N);
#	endif
		}
#endif
		ambient = Color::ApplyAmbientBalance(ambient) * weight;
		float3 color = ambient;
#if defined(SKYLIGHTING)
#	if defined(IBL)
		if (!SharedData::iblSettings.EnableIBL)
#	endif
			Skylighting::ApplySkylighting(color, ambient, weight, visibility);
#endif
		return color;
	}

#if defined(PBR_GRASS)
	void DirectPBR(out DirectLightingOutput output, DirectContext context, MaterialProperties material,
		Surface surface, Fuzz::Layer fuzz, float specularWeight, float backVisibility, bool detail)
	{
		output = (DirectLightingOutput)0;
		float3 N = context.worldNormal;
		float3 V = context.viewDir;
		float3 L = context.lightDir;
		float3 throughput = (1 - surface.specularAlbedo) * EncodeEnergy((1 - fuzz.weightedAlbedo).xxx, true);
		DirectScattering(surface, context.lightColor * BRDF::Diffuse_Lambert() * throughput, dot(N, L),
			SharedData::grassLightingSettings.PBRWrappedLightingAmount, context.detailedShadow, context.softShadow, backVisibility,
			output.diffuse, output.transmission);
		[branch] if (detail)
		{
			N = ViewNormal(N, V);
			float NdotL = saturate(dot(N, L));
			float NdotV = clamp(dot(N, V), EPSILON_DOT_CLAMP, 1);
			float D = BRDF::D_GGX(material.Roughness, saturate(dot(N, context.halfVector)));
			float visibility = BRDF::Vis_SmithJoint(material.Roughness, NdotV, max(NdotL, EPSILON_DOT_CLAMP));
			float3 F = BRDF::F_Schlick(material.F0, saturate(dot(V, context.halfVector)));
			output.specular = specularWeight * D * visibility * F * context.lightColor * context.detailedShadow * NdotL * fuzz.specularThroughput;
			[branch] if (fuzz.weightedAlbedo > 0)
			{
				float3 reflection = Fuzz::FuzzLobe(L, fuzz) * context.detailedShadow;
				float3 transmission = DecodeEnergy(surface.backTransmission, true) * Fuzz::FuzzLobe(reflect(L, fuzz.N), fuzz) * context.softShadow * backVisibility;
				output.specular += fuzz.weightedAlbedo * fuzz.color * context.lightColor * (reflection + transmission);
			}
		}
	}

	void IndirectPBR(out IndirectLobeWeights lobes, out float3 front, out float3 back,
		MaterialProperties material, Surface surface, Fuzz::Layer fuzz, float NdotV)
	{
		float3 substrate = saturate(MultiBounceAO(material.BaseColor, material.AO)) * (1 - surface.specularAlbedo);
		float3 throughput = substrate * EncodeEnergy((1 - fuzz.weightedAlbedo).xxx, true);
		lobes.diffuse = EncodeEnergy(DecodeEnergy(surface.reflection * substrate, true) * (1 - fuzz.weightedAlbedo) + fuzz.weightedAlbedo * fuzz.color * material.AO, true);
		front = surface.frontTransmission * throughput;
		back = surface.backTransmission * throughput;
		lobes.specular = surface.specularAlbedo * fuzz.specularThroughput * SpecularOcclusion(NdotV, material.Roughness * material.Roughness, material.AO);
	}
#endif
}
#endif
