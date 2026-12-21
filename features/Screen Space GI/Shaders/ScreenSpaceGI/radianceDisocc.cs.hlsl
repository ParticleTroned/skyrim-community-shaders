#include "Common/Color.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/VR.hlsli"
#include "ScreenSpaceGI/common.hlsli"

// AO-only temporal path does not need scene radiance.
#ifdef GI
Texture2D<half4> srcDiffuse : register(t0);
#endif
Texture2D<half> srcCurrDepth : register(t1);
Texture2D<half4> srcCurrNormal : register(t2);
Texture2D<half3> srcPrevGeo : register(t3);  // maybe half-res
Texture2D<float4> srcMotionVec : register(t4);
Texture2D<unorm float> srcAccumFrames : register(t5);  // maybe half-res
Texture2D<float> srcPrevAo : register(t6);             // maybe half-res
#ifdef GI
Texture2D<half4> srcPrevIlY : register(t7);         // maybe half-res
Texture2D<half2> srcPrevIlCoCg : register(t8);      // maybe half-res
Texture2D<half4> srcPrevGISpecular : register(t9);  // maybe half-res
Texture2D<float> srcNDCDepth : register(t10);
#endif

#ifdef GI
RWTexture2D<float3> outRadianceDisocc : register(u0);
#endif
RWTexture2D<unorm float> outAccumFrames : register(u1);
RWTexture2D<float> outRemappedAo : register(u2);
#ifdef GI
RWTexture2D<float4> outRemappedIlY : register(u3);
RWTexture2D<float2> outRemappedIlCoCg : register(u4);
RWTexture2D<float4> outRemappedPrevGISpecular : register(u5);
#endif

#if defined(TEMPORAL_DENOISER) || defined(HALF_RATE)
#	define REPROJECTION
#endif

#ifdef TEMPORAL_DENOISER
/** Projects a stationary surface into the previous eye, falling back when projection is invalid. */
float2 StaticPreviousScreenPosition(float3 cameraRelativePosition, uint eyeIndex, float2 fallback)
{
#	ifdef VR
	const float3 previousPosition = cameraRelativePosition + (FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPreviousPosAdjust[eyeIndex].xyz);
	const float4 previousClip = mul(FrameBuffer::CameraPreviousViewProjUnjittered[eyeIndex], float4(previousPosition, 1.0));
	if (all(isfinite(previousClip)) && previousClip.w > 0.0) {
		const float2 previousScreen = previousClip.xy / previousClip.w * float2(0.5, -0.5) + 0.5;
		if (all(isfinite(previousScreen)))
			return previousScreen;
	}
#	endif
	return fallback;
}
#endif

void readHistory(
	uint eyeIndex, float curr_depth, float3 curr_pos, int2 pixCoord, float bilinear_weight,
	inout float prev_ao, inout half4 prev_y, inout half2 prev_co_cg, inout half3 prev_ambient, inout float accum_frames, inout half4 prev_gi_specular, inout float wsum)
{
	pixCoord = ClampHistoryPixelCoord(pixCoord, eyeIndex);
	const float2 uv = (pixCoord + .5) * RCP_OUT_FRAME_DIM;
	const float2 screen_pos = Stereo::ConvertFromStereoUV(uv, eyeIndex);
	if (any(screen_pos < 0) || any(screen_pos > 1))
		return;

	const half3 prev_geo = srcPrevGeo[pixCoord];
	const float prev_depth = prev_geo.x;
	// const float3 prev_normal = GBuffer::DecodeNormal(prev_geo.yz);  // prev normal is already world

	if (abs(curr_depth - prev_depth) > curr_depth * DepthDisocclusion * 3)
		return;

	float3 prev_pos = ScreenToViewPosition(screen_pos, prev_depth, eyeIndex);
	prev_pos = ViewToWorldPosition(prev_pos, PrevInvViewMat[eyeIndex]) + FrameBuffer::CameraPreviousPosAdjust[eyeIndex].xyz;

	float3 delta_pos = curr_pos - prev_pos;
	// float normal_prod = dot(curr_normal, prev_normal);

	const float movement_thres = curr_depth * DepthDisocclusion;

	bool depth_pass = dot(delta_pos, delta_pos) < movement_thres * movement_thres;
	// bool normal_pass = normal_prod * normal_prod > NormalDisocclusion;
	if (depth_pass) {
#ifdef TEMPORAL_DENOISER
		prev_ao += srcPrevAo[pixCoord] * bilinear_weight;
#	ifdef GI
		prev_y += srcPrevIlY[pixCoord] * bilinear_weight;
		prev_co_cg += srcPrevIlCoCg[pixCoord] * bilinear_weight;
#	endif
		accum_frames += srcAccumFrames[pixCoord] * bilinear_weight;
#	if defined(GI) && defined(GI_SPECULAR)
		prev_gi_specular += srcPrevGISpecular[pixCoord] * bilinear_weight;
#	endif
#endif
		wsum += bilinear_weight;
	}
};

#ifdef GI
/** @brief Exclude sky before radiance mip filtering, retaining only this eye's active surface samples. */
half3 LoadSurfaceRadiance(uint2 pixCoord, uint eyeIndex)
{
	float3 radiance = 0;
#	if defined(HALF_RES) || defined(QUARTER_RES)
	const int2 minCoord = ClampFramePixelCoord(int2(0, 0), eyeIndex, FrameDim);
	const int2 maxCoord = ClampFramePixelCoord(int2(FrameDim), eyeIndex, FrameDim);
	const int2 topLeft = int2(pixCoord << RES_MIP) + (1 << (RES_MIP - 1)) - 1;
	[branch] if (any(topLeft < minCoord) || any(topLeft + 1 > maxCoord))
	{
		uint surfaceCount = 0;
		[unroll] for (uint y = 0; y < 2; ++y)
			[unroll] for (uint x = 0; x < 2; ++x)
		{
			const int2 tap = clamp(topLeft + int2(x, y), minCoord, maxCoord);
			[branch] if (DepthOrder::IsSceneDepth(srcNDCDepth.Load(int3(tap, 0))))
			{
				radiance += srcDiffuse.Load(int3(tap, 0)).rgb;
				++surfaceCount;
			}
		}
		radiance /= max(surfaceCount, 1u);
	}
	else
	{
		// Integer-aligned texel corners keep depth gathers and colour filtering on the same footprint.
		const float2 texCoord = (topLeft + 1.0) * RcpTexDim;
		const float4 depths = srcNDCDepth.GatherRed(samplerPointClamp, texCoord);
		const bool4 surface = bool4(DepthOrder::IsSceneDepth(depths.x), DepthOrder::IsSceneDepth(depths.y), DepthOrder::IsSceneDepth(depths.z), DepthOrder::IsSceneDepth(depths.w));
		const float surfaceCount = dot(float4(surface), 1.0.xxxx);
		[branch] if (surfaceCount == 4)
			radiance = srcDiffuse.SampleLevel(samplerLinearClamp, texCoord, 0).rgb;
		else if (surfaceCount > 0)
		{
			const float4 red = srcDiffuse.GatherRed(samplerPointClamp, texCoord);
			const float4 green = srcDiffuse.GatherGreen(samplerPointClamp, texCoord);
			const float4 blue = srcDiffuse.GatherBlue(samplerPointClamp, texCoord);
			// Select away sky values before arithmetic so nonfinite sky colour cannot poison surface radiance.
			radiance = float3(dot(surface ? red : 0.0, 1.0.xxxx),
						   dot(surface ? green : 0.0, 1.0.xxxx),
						   dot(surface ? blue : 0.0, 1.0.xxxx)) /
			           surfaceCount;
		}
	}
#	else
	[branch] if (DepthOrder::IsSceneDepth(srcNDCDepth[pixCoord]))
		radiance = srcDiffuse[pixCoord].rgb;
#	endif
	return radiance;
}
#endif

[numthreads(8, 8, 1)] void main(const uint2 pixCoord : SV_DispatchThreadID) {
	if (any(pixCoord >= uint2(OUT_FRAME_DIM)))
		return;
	const float2 frameScale = FrameDim * RcpTexDim;

	const float2 uv = (pixCoord + .5) * RCP_OUT_FRAME_DIM;
	const uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(uv);
	const float2 screen_pos = Stereo::ConvertFromStereoUV(uv, eyeIndex);

	float2 prev_screen_pos = screen_pos;
#ifdef REPROJECTION
	prev_screen_pos += FULLRES_LOAD(srcMotionVec, pixCoord, uv * frameScale, samplerLinearClamp).xy;
#endif
	float2 prev_uv = Stereo::ConvertToStereoUV(prev_screen_pos, eyeIndex);

	half3 prev_ambient = 0;
	float prev_ao = 0;
	half4 prev_y = 0;
	half2 prev_co_cg = 0;
	half4 prev_gi_specular = 0;
	float accum_frames = 0;
	float wsum = 0;

	const float curr_depth = READ_DEPTH(srcCurrDepth, pixCoord);

	if (curr_depth < FP_Z) {
#ifdef GI
		outRadianceDisocc[pixCoord] = half3(0, 0, 0);
#endif
#ifdef TEMPORAL_DENOISER
		outAccumFrames[pixCoord] = 1.0 / 255.0;
		outRemappedAo[pixCoord] = 0;
#	ifdef GI
		outRemappedIlY[pixCoord] = half4(0, 0, 0, 0);
		outRemappedIlCoCg[pixCoord] = half2(0, 0);
#		ifdef GI_SPECULAR
		outRemappedPrevGISpecular[pixCoord] = 0;
#		endif
#	endif
#endif
		return;
	}

#ifdef REPROJECTION
	float2 staticPrevScreenPos = screen_pos;
	if ((curr_depth <= DepthFadeRange.y) && all(isfinite(prev_screen_pos)) && !(any(prev_screen_pos < 0) || any(prev_screen_pos > 1))) {
		// float3 curr_normal = GBuffer::DecodeNormal(srcCurrNormal[pixCoord]);
		// curr_normal = ViewToWorldVector(curr_normal, FrameBuffer::CameraViewInverse[eyeIndex]);
		float3 curr_pos = ScreenToViewPosition(screen_pos, curr_depth, eyeIndex);
		curr_pos = ViewToWorldPosition(curr_pos, FrameBuffer::CameraViewInverse[eyeIndex]);
#	ifdef TEMPORAL_DENOISER
		staticPrevScreenPos = StaticPreviousScreenPosition(curr_pos, eyeIndex, screen_pos);
#	endif
		curr_pos += FrameBuffer::CameraPosAdjust[eyeIndex].xyz;

		float2 prev_px_coord = prev_uv * OUT_FRAME_DIM;
		int2 prev_px_lu = floor(prev_px_coord - 0.5);
		float2 bilinear_weights = prev_px_coord - 0.5 - prev_px_lu;

		readHistory(eyeIndex, curr_depth, curr_pos,
			prev_px_lu, (1 - bilinear_weights.x) * (1 - bilinear_weights.y),
			prev_ao, prev_y, prev_co_cg, prev_ambient, accum_frames, prev_gi_specular, wsum);
		readHistory(eyeIndex, curr_depth, curr_pos,
			prev_px_lu + int2(1, 0), bilinear_weights.x * (1 - bilinear_weights.y),
			prev_ao, prev_y, prev_co_cg, prev_ambient, accum_frames, prev_gi_specular, wsum);
		readHistory(eyeIndex, curr_depth, curr_pos,
			prev_px_lu + int2(0, 1), (1 - bilinear_weights.x) * bilinear_weights.y,
			prev_ao, prev_y, prev_co_cg, prev_ambient, accum_frames, prev_gi_specular, wsum);
		readHistory(eyeIndex, curr_depth, curr_pos,
			prev_px_lu + int2(1, 1), bilinear_weights.x * bilinear_weights.y,
			prev_ao, prev_y, prev_co_cg, prev_ambient, accum_frames, prev_gi_specular, wsum);

		if (wsum > 1e-2) {
			float rcpWsum = rcp(wsum);
#	ifdef TEMPORAL_DENOISER
			prev_ao *= rcpWsum;
#		ifdef GI
			prev_y *= rcpWsum;
			prev_co_cg *= rcpWsum;
#		endif
			accum_frames *= rcpWsum;
#		if defined(GI) && defined(GI_SPECULAR)
			prev_gi_specular *= rcpWsum;
#		endif
#	endif
		}
	}
#endif

	half3 radiance = 0;
#ifdef GI
	radiance = Color::RadianceToLinear(LoadSurfaceRadiance(pixCoord, eyeIndex) * GIStrength);
	radiance = filterNaN(radiance);
	radiance = filterInf(radiance);
	outRadianceDisocc[pixCoord] = radiance;
#endif

#ifdef TEMPORAL_DENOISER
	float prevAccum = wsum > 1e-2 ? accum_frames * 255.0 : 0.0;
	// Limit motion multiplied by history to about 16 pixels at 2160 lines.
#	ifdef VR
	const float eyeAspect = 0.5 * FrameDim.x * RcpFrameDim.y;
#	else
	const float eyeAspect = FrameDim.x * RcpFrameDim.y;
#	endif
	// Camera reprojection preserves stationary VR surfaces; only residual motion limits history.
	float2 motionVec = (prev_screen_pos - staticPrevScreenPos) * float2(eyeAspect, 1.0);
	float motionSpeed = all(isfinite(motionVec)) ? length(motionVec) : 1.0;
	float motionMaxAccum = min(max((16.0 / 2160.0) / max(motionSpeed, 1e-6), 2.0), MaxAccumFrames);

	accum_frames = max(1, min(prevAccum + 1, motionMaxAccum));
	outAccumFrames[pixCoord] = accum_frames / 255.0;
	outRemappedAo[pixCoord] = prev_ao;
#	ifdef GI
	outRemappedIlY[pixCoord] = prev_y;
	outRemappedIlCoCg[pixCoord] = prev_co_cg;
	outRemappedPrevGISpecular[pixCoord] = prev_gi_specular;
#	endif
#endif
}
