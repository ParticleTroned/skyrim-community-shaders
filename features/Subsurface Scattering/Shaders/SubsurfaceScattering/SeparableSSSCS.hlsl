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
	uint2 SSSReceiverY0;
	uint4 SSSDispatchRects[2];
	uint SSSDispatchSplit;
	uint2 SSSReceiverY1;
	uint dispatchPad;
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
	uint region = DTid.x >= SSSDispatchSplit ? 1 : 0;
	uint4 rect = SSSDispatchRects[region];
#if !defined(BURLEY) && !defined(HORIZONTAL)
	// Horizontal intermediates include donor rows that have no final skin receivers.
	uint2 receiverY = region ? SSSReceiverY1 : SSSReceiverY0;
	rect.yw = receiverY;
#endif
	DTid.x -= region ? SSSDispatchSplit : 0;
	DTid.xy += rect.xy;
	// Rounded groups must never read or write outside their produced region.
	if (any(DTid.xy >= rect.zw) || any(DTid.xy >= SSSActiveDim) || any(DTid.xy >= SSSBufferDim))
		return;

	float2 texCoord = (DTid.xy + 0.5) * SharedData::BufferDim.zw;
	uint eyeIndex = SSSGetEyeIndex(DTid.xy);

#if defined(BURLEY)

	float sssAmount = saturate(MaskTexture[DTid.xy].x);

	// Non-skin pixels inside each produced region must remain valid for
	// composition and region-copy fallback.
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

	float sssAmount = saturate(MaskTexture[DTid.xy].x);
	float humanClass = MaskTexture[DTid.xy].y;
	bool humanProfile = humanClass > 0.5;

	float4 color = SSSSBlurCS(DTid.xy, eyeIndex, float2(1.0, 0.0), sssAmount, humanProfile);
	SSSRW[DTid.xy] = max(0, color);

#else

	float sssAmount = saturate(MaskTexture[DTid.xy].x);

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
