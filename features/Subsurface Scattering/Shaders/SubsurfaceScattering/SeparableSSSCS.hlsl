RWTexture2D<float4> SSSRW : register(u0);

Texture2D<float4> ColorTexture : register(t0);
Texture2D<float4> DepthTexture : register(t1);
Texture2D<float4> MaskTexture : register(t2);
Texture2D<float4> AlbedoTexture : register(t3);
Texture2D<float4> NormalTexture : register(t4);

#define SSSS_N_SAMPLES 21

cbuffer PerFrameSSS : register(b1)
{
	float4 Kernels[SSSS_N_SAMPLES + SSSS_N_SAMPLES];
	float4 BaseProfile;
	float4 HumanProfile;
	float SSSS_FOVY;
	uint BurleySamples;
	uint2 SSSActiveDim;
	float4 MeanFreePathBase;
	float4 MeanFreePathHuman;
	uint2 SSSBufferDim;
	uint2 pad;
};

#include "Common/Color.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"
#include "SubsurfaceScattering/Viewport.hlsli"

#if defined(BURLEY)
#	include "SubsurfaceScattering/Burley.hlsli"
#else
#	include "SubsurfaceScattering/SeparableSSS.hlsli"
#endif

[numthreads(8, 8, 1)] void main(uint3 DTid : SV_DispatchThreadID) {
	// Early exit if dispatch thread is outside screen bounds
	if (any(DTid.xy >= SSSBufferDim))
		return;

	float2 texCoord = (DTid.xy + 0.5) * SharedData::BufferDim.zw;
	// Preserve padding in the produced diffuse rectangle without sampling inactive masks.
	if (any(DTid.xy >= SSSActiveDim)) {
#if defined(BURLEY)
		SSSRW[DTid.xy] = ColorTexture[DTid.xy];
#elif defined(HORIZONTAL)
		float4 color = ColorTexture[DTid.xy];
		color.rgb = Color::IrradianceToLinear(color.rgb);
		SSSRW[DTid.xy] = color;
#endif
		return;
	}
	uint eyeIndex = SSSGetEyeIndex(DTid.xy);

#if defined(BURLEY)

	float sssAmount = saturate(MaskTexture[DTid.xy].x);

	// The temporary is a complete diffuse input. Preserve non-SSS pixels so
	// composition and copy fallback cannot read stale skin-mask data.
	if (sssAmount > 0.0) {
		float humanClass = MaskTexture[DTid.xy].y;
		bool humanProfile = humanClass > 0.5;
		bool isFemale = humanClass > 1.5;

		float4 color = BurleyNormalizedSS(DTid.xy, texCoord, eyeIndex, sssAmount, humanProfile, isFemale);
		SSSRW[DTid.xy] = max(0, color);
	} else {
		SSSRW[DTid.xy] = ColorTexture[DTid.xy];
	}

#elif defined(HORIZONTAL)

	float sssAmount = MaskTexture[DTid.xy].x;
	float humanClass = MaskTexture[DTid.xy].y;
	bool humanProfile = humanClass > 0.5;

	float4 color = SSSSBlurCS(DTid.xy, eyeIndex, float2(1.0, 0.0), sssAmount, humanProfile);
	SSSRW[DTid.xy] = max(0, color);

#else

	float sssAmount = MaskTexture[DTid.xy].x;

	if (sssAmount > 0.0) {
		float humanClass = MaskTexture[DTid.xy].y;
		bool humanProfile = humanClass > 0.5;

		float4 originalColor = SSSRW[DTid.xy];
		float4 color = SSSSBlurCS(DTid.xy, eyeIndex, float2(0.0, 1.0), sssAmount, humanProfile);
		color.rgb = Color::IrradianceToGamma(color.rgb);
		SSSRW[DTid.xy] = float4(color.rgb, originalColor.a);
	}

#endif
}
