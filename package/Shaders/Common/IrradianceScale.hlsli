#ifndef CSX_IRRADIANCE_SCALE_HLSLI
#define CSX_IRRADIANCE_SCALE_HLSLI

#include "Common/Color.hlsli"

namespace Color
{
	// Cancel the irradiance round trip while retaining the active transfer's sign policy.
	float3 ScaleIrradianceByLinear(float3 irradiance, float scale)
	{
		return UseLinearLightingColorAdjustments() ? irradiance * scale : abs(irradiance) * LinearToSkyrimGamma(scale);
	}

	float3 ScaleIrradianceByLinear(float3 irradiance, float3 scale)
	{
		return UseLinearLightingColorAdjustments() ? irradiance * scale : abs(irradiance) * LinearToSkyrimGamma(scale);
	}

	float ScaleIrradianceByLinear(float irradiance, float scale)
	{
		return UseLinearLightingColorAdjustments() ? irradiance * scale : abs(irradiance) * LinearToSkyrimGamma(scale);
	}

	float3 MultiplyIrradiance(float3 irradiance, float scale)
	{
		float3 product = irradiance * scale;
		return UseLinearLightingColorAdjustments() ? product : abs(product);
	}
}

#endif
