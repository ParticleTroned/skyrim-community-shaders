#ifndef DYNAMICCUBEMAPS_HLSLI
#define DYNAMICCUBEMAPS_HLSLI

#include "Common/BRDF.hlsli"
#include "Common/IrradianceScale.hlsli"

#if defined(SKYLIGHTING)
#	include "Skylighting/Skylighting.hlsli"
#endif

#if defined(IBL)
#	include "IBL/IBL.hlsli"
#endif

namespace DynamicCubemaps
{
	TextureCube<float3> EnvReflectionsTexture : register(t30);
	TextureCube<float3> EnvTexture : register(t31);

#if !defined(WATER)

#	if defined(IBL) && defined(LIGHTING)
	bool ShouldUseStaticIBL()
	{
		const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);
		const bool inReflection = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection);
		return SharedData::iblSettings.EnableStaticIBL && !inWorld && !inReflection;
	}
#	endif

	float3 ComputeSpecularIrradiance(float3 R, float level, float directionalAmbientColorSpecular, float skylightingSpecular, float skylightingVisibility)
	{
		float3 result = 0.0;
#	if defined(IBL)
		if (SharedData::iblSettings.EnableIBL) {
			result = ImageBasedLighting::ComputeSpecularIBL(
				EnvTexture,
				EnvReflectionsTexture,
				SampColorSampler,
				R,
				level,
				directionalAmbientColorSpecular,
				skylightingSpecular,
				skylightingVisibility);
		} else
#	endif
		{
			// Fallback without IBL: normalize-by-luminance with DALC
#	if defined(SKYLIGHTING)
			if (SharedData::InInterior) {
				float3 specularIrradiance = EnvTexture.SampleLevel(SampColorSampler, R, level);
				float specularIrradianceLuminance = Color::RGBToLuminance(EnvTexture.SampleLevel(SampColorSampler, R, 15));
				specularIrradiance = (specularIrradiance / max(specularIrradianceLuminance, 0.001)) * directionalAmbientColorSpecular;
				result = Color::IrradianceToLinear(specularIrradiance);
			} else {
				float3 specularIrradianceReflections = 0.0;
				if (skylightingSpecular > 0.0) {
					specularIrradianceReflections = EnvReflectionsTexture.SampleLevel(SampColorSampler, R, level);
					float lum = Color::RGBToLuminance(EnvReflectionsTexture.SampleLevel(SampColorSampler, R, 15));
					specularIrradianceReflections = (specularIrradianceReflections / max(lum, 0.001)) * directionalAmbientColorSpecular;
					specularIrradianceReflections = Color::IrradianceToLinear(specularIrradianceReflections);
				}

				float3 specularIrradiance = 0.0;
				if (skylightingSpecular < 1.0) {
					specularIrradiance = EnvTexture.SampleLevel(SampColorSampler, R, level);
					float lum = Color::RGBToLuminance(EnvTexture.SampleLevel(SampColorSampler, R, 15));
					float dalcScaled = Color::ScaleIrradianceByLinear(directionalAmbientColorSpecular, skylightingSpecular);
					specularIrradiance = (specularIrradiance / max(lum, 0.001)) * dalcScaled;
					specularIrradiance = Color::IrradianceToLinear(specularIrradiance);
				}
				result = lerp(specularIrradiance, specularIrradianceReflections, skylightingSpecular);
			}
#	else
			float3 specularIrradiance = EnvReflectionsTexture.SampleLevel(SampColorSampler, R, level);
			float specularIrradianceLuminance = Color::RGBToLuminance(EnvReflectionsTexture.SampleLevel(SampColorSampler, R, 15));
			specularIrradiance = (specularIrradiance / max(specularIrradianceLuminance, 0.001)) * directionalAmbientColorSpecular;
			result = Color::IrradianceToLinear(specularIrradiance);
#	endif
		}
		return Color::ApplyAmbientBalanceLinear(result);
	}

#	if defined(SKYLIGHTING)
	float3 GetDynamicCubemapSpecularIrradianceInternal(float2 uv, float3 N, float3 VN, float3 V, float roughness, float3 R, sh2 skylighting, float skylightingFadeOut)
#	else
	float3 GetDynamicCubemapSpecularIrradianceInternal(float2 uv, float3 N, float3 VN, float3 V, float roughness, float3 R)
#	endif
	{
		// Horizon specular occlusion
		// https://marmosetco.tumblr.com/post/81245981087
		float horizon = min(1.0 + dot(R, VN), 1.0);
		horizon *= horizon * horizon;

#	if defined(DEFERRED)
		return horizon;
#	else
		float NoV = saturate(dot(N, V));

		float level = roughness * SharedData::cubemapCreatorSettings.MaxMipLevel;

		float3 finalIrradiance = 0;

		float directionalAmbientColorSpecular = Color::RGBToLuminance(Color::Ambient(
													max(0, SharedData::GetAmbient(R)))) *
		                                        Color::ReflectionNormalisationScale;
		float skylightingSpecular = 1.0;
		float skylightingVisibility = 1.0;

#		if defined(IBL) && defined(LIGHTING)
		const bool useStaticIBL = ShouldUseStaticIBL();
#		else
		const bool useStaticIBL = false;
#		endif

		if (!useStaticIBL) {
#		if defined(SKYLIGHTING)
			if (!SharedData::InInterior) {
				sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(N, V, roughness);
				skylightingSpecular = Skylighting::EvaluateSpecular(skylighting, specularLobe, skylightingFadeOut);
#			if defined(IBL)
				if (SharedData::iblSettings.EnableIBL && SharedData::iblSettings.DALCMode == 3) {
					skylightingVisibility = Skylighting::EvaluateVisibility(skylighting, skylightingFadeOut);
				}
#			endif
			} else {
				skylightingSpecular = 0.0;
			}
#		endif
			finalIrradiance = ComputeSpecularIrradiance(R, level, directionalAmbientColorSpecular, skylightingSpecular, skylightingVisibility);
		} else {
#		if defined(IBL) && defined(LIGHTING)
			// StaticSpecularIBLTexture is hardcoded to 8 mips (IBL.cpp); do not share the dynamic cubemap scale.
			float3 specularIrradiance = ImageBasedLighting::StaticSpecularIBLTexture.SampleLevel(SampColorSampler, R.xzy, roughness * 7.0).xyz;
			finalIrradiance = specularIrradiance;
#		endif
		}

		return finalIrradiance;
#	endif
	}

#	if defined(SKYLIGHTING)
	float3 GetDynamicCubemapSpecularIrradiance(float2 uv, float3 N, float3 VN, float3 V, float roughness, sh2 skylighting, float skylightingFadeOut)
	{
		return GetDynamicCubemapSpecularIrradianceInternal(uv, N, VN, V, roughness, reflect(-V, N), skylighting, skylightingFadeOut);
	}

	float3 GetDynamicCubemapSpecularIrradianceBiased(float2 uv, float3 N, float3 VN, float3 V, float roughness, float3 sampleDirection, sh2 skylighting, float skylightingFadeOut)
	{
		return GetDynamicCubemapSpecularIrradianceInternal(uv, N, VN, V, roughness, normalize(sampleDirection), skylighting, skylightingFadeOut);
	}
#	else
	float3 GetDynamicCubemapSpecularIrradiance(float2 uv, float3 N, float3 VN, float3 V, float roughness)
	{
		return GetDynamicCubemapSpecularIrradianceInternal(uv, N, VN, V, roughness, reflect(-V, N));
	}

	float3 GetDynamicCubemapSpecularIrradianceBiased(float2 uv, float3 N, float3 VN, float3 V, float roughness, float3 sampleDirection)
	{
		return GetDynamicCubemapSpecularIrradianceInternal(uv, N, VN, V, roughness, normalize(sampleDirection));
	}
#	endif

#	if defined(SKYLIGHTING)
	float3 GetDynamicCubemap(float3 N, float3 VN, float3 V, float roughness, float3 F0, sh2 skylighting, float skylightingFadeOut)
#	else
	float3 GetDynamicCubemap(float3 N, float3 VN, float3 V, float roughness, float3 F0)
#	endif
	{
		float3 R = reflect(-V, N);
		float NoV = saturate(dot(N, V));

		float level = roughness * SharedData::cubemapCreatorSettings.MaxMipLevel;

		float2 specularBRDF = BRDF::EnvBRDF(roughness, NoV);

		// Horizon specular occlusion
		// https://marmosetco.tumblr.com/post/81245981087
		float horizon = min(1.0 + dot(R, VN), 1.0);
		horizon *= horizon * horizon;

#	if defined(DEFERRED)
		return horizon * (F0 * specularBRDF.x + specularBRDF.y);
#	else
		float3 finalIrradiance = 0;
		float directionalAmbientColorSpecular = Color::RGBToLuminance(Color::Ambient(max(0, SharedData::GetAmbient(R)))) * Color::ReflectionNormalisationScale;
		float skylightingSpecular = 1.0;
		float skylightingVisibility = 1.0;

#		if defined(IBL) && defined(LIGHTING)
		if (ShouldUseStaticIBL()) {
			float3 specularIrradiance = ImageBasedLighting::StaticSpecularIBLTexture.SampleLevel(SampColorSampler, R.xzy, roughness * 7.0).xyz;
			finalIrradiance += specularIrradiance;
			return horizon * (F0 * specularBRDF.x + specularBRDF.y) * finalIrradiance;
		}
#		endif

#		if defined(SKYLIGHTING)
		if (!SharedData::InInterior) {
			sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(N, V, roughness);
			skylightingSpecular = Skylighting::EvaluateSpecular(skylighting, specularLobe, skylightingFadeOut);
#			if defined(IBL)
			if (SharedData::iblSettings.EnableIBL && SharedData::iblSettings.DALCMode == 3) {
				skylightingVisibility = Skylighting::EvaluateVisibility(skylighting, skylightingFadeOut);
			}
#			endif
		} else {
			skylightingSpecular = 0.0;
		}
#		endif

		finalIrradiance = ComputeSpecularIrradiance(R, level, directionalAmbientColorSpecular, skylightingSpecular, skylightingVisibility);

		return horizon * (F0 * specularBRDF.x + specularBRDF.y) * finalIrradiance;
#	endif
	}
#endif  // !WATER
}
#endif  // DYNAMICCUBEMAPS_HLSLI
