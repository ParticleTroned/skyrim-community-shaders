#ifndef CSX_FUZZ_HLSLI
#define CSX_FUZZ_HLSLI

#include "Common/LightingMath.hlsli"

namespace Fuzz
{
	// OpenPBR sheen fits from MaterialX (Zeltner et al. 2022).
	float FuzzDirectionalAlbedo(float NdotV, float roughness)
	{
		float s = roughness * (0.0206607 + 1.58491 * roughness) / (0.0379424 + roughness * (1.32227 + roughness));
		float m = roughness * (-0.193854 + roughness * (-1.14885 + roughness * (1.7932 - 0.95943 * roughness * roughness))) / (0.046391 + roughness);
		float o = roughness * (0.000654023 + (-0.0207818 + 0.119681 * roughness) * roughness) / (1.26264 + roughness * (-1.92021 + roughness));
		float d = (NdotV - m) / s;
		return exp(-0.5 * d * d) / (s * sqrt(Math::TAU)) + o;
	}

	struct Layer
	{
		float roughness;
		float NdotV;
		float3 color;
		float weightedAlbedo;
		float specularThroughput;
		float3 X;
		float3 Y;
		float3 N;
		float aInv;
		float bInv;
	};

	/// Resolve layer energy without constructing the direct-light transform.
	Layer CreateLayer(float3 color, float weight, float authoredRoughness, float roughness, float NdotV)
	{
		Layer fuzz = (Layer)0;
		fuzz.specularThroughput = 1;
		fuzz.NdotV = clamp(NdotV, EPSILON_DOT_CLAMP, 1);
		[branch] if (weight > 0)
		{
			fuzz.roughness = clamp(authoredRoughness >= 0 ? authoredRoughness : roughness, 0.01, 1);
			weight = saturate(weight);
			fuzz.color = saturate(color);
			fuzz.weightedAlbedo = saturate(weight * FuzzDirectionalAlbedo(fuzz.NdotV, fuzz.roughness));
			// Legacy masks replace substrate specular; authored roughness uses layer energy.
			fuzz.specularThroughput = authoredRoughness < 0 ? 1 - weight : 1 - fuzz.weightedAlbedo;
		}
		return fuzz;
	}

	/// Cache the view-dependent transform once for all lights affecting this pixel.
	Layer Create(float3 color, float weight, float authoredRoughness, float roughness, float3 N, float3 V)
	{
		N = dot(N, V) < 0 ? -N : N;
		float NdotV = clamp(dot(N, V), EPSILON_DOT_CLAMP, 1);
		Layer fuzz = CreateLayer(color, weight, authoredRoughness, roughness, NdotV);
		[branch] if (fuzz.weightedAlbedo > 0)
		{
			roughness = fuzz.roughness;
			float3 fallback = normalize(cross(abs(N.z) < 0.999 ? float3(0, 0, 1) : float3(0, 1, 0), N));
			fuzz.X = SafeNormalizeLighting(V - N * NdotV, fallback, 1e-8);
			fuzz.Y = cross(N, fuzz.X);
			fuzz.N = N;
			fuzz.aInv = (2.58126 * NdotV + 0.813703 * roughness) * roughness / (1 + 0.310327 * NdotV * NdotV + 2.60994 * NdotV * roughness);
			fuzz.bInv = sqrt(1 - NdotV) * (roughness - 1) * roughness * roughness * roughness /
			            (0.0000254053 + 1.71228 * NdotV - 1.71506 * NdotV * roughness + 1.34174 * roughness * roughness);
		}
		return fuzz;
	}

	float FuzzLobe(float3 L, Layer fuzz)
	{
		float3 w = float3(dot(L, fuzz.X), dot(L, fuzz.Y), dot(L, fuzz.N));
		float3 wo = float3(fuzz.aInv * w.x + fuzz.bInv * w.z, fuzz.aInv * w.y, w.z);
		float scale = fuzz.aInv / max(dot(wo, wo), 1e-20);
		return max(wo.z, 0) * Math::INV_PI * scale * scale;
	}

}

#endif
