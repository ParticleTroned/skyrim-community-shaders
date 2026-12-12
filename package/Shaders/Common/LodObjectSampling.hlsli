#ifndef LOD_OBJECT_SAMPLING_HLSLI
#define LOD_OBJECT_SAMPLING_HLSLI

namespace LodObjectSampling
{
	float4 SampleColor(Texture2D<float4> sourceTexture, SamplerState samplerState, float2 uv, float mipBias)
	{
		float4 color = sourceTexture.SampleBias(samplerState, uv, max(mipBias, 0.0));
		// Keep alpha aligned with the depth pass while filtering unstable LOD color.
		[branch] if (mipBias < 0.0)
			color.a = sourceTexture.SampleBias(samplerState, uv, mipBias).a;
		return color;
	}

	float4 SampleNormal(Texture2D<float4> sourceTexture, SamplerState samplerState, float2 uv, float mipBias)
	{
		return sourceTexture.SampleBias(samplerState, uv, max(mipBias, 0.0));
	}
}

#endif
