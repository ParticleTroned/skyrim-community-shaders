// depth-aware upsampling: https://gist.github.com/pixelmager/a4364ea18305ed5ca707d89ddc5f8743

#include "Common/FastMath.hlsli"
#include "ScreenSpaceGI/common.hlsli"

Texture2D<half> srcDepth : register(t0);
Texture2D<half> srcAo : register(t1);  // half-res
#ifdef GI
Texture2D<half4> srcIlY : register(t2);     // half-res
Texture2D<half2> srcIlCoCg : register(t3);  // half-res
#	ifdef GI_SPECULAR
Texture2D<half4> srcGiSpecular : register(t4);  // half-res
#	endif
#endif

RWTexture2D<half> outAo : register(u0);
#ifdef GI
RWTexture2D<half4> outIlY : register(u1);
RWTexture2D<half2> outIlCoCg : register(u2);
#	ifdef GI_SPECULAR
RWTexture2D<half4> outGiSpecular : register(u3);
#	endif
#endif

#define min4(v) min(min(v.x, v.y), min(v.z, v.w))
#define max4(v) max(max(v.x, v.y), max(v.z, v.w))

#define BLEND_WEIGHT(a, b, c, d, w, sumw) ((a * w.x + b * w.y + c * w.z + d * w.w) / max(sumw, 1e-5))

[numthreads(8, 8, 1)] void main(const uint2 dtid : SV_DispatchThreadID) {
	// Early exit if dispatch thread is outside frame bounds
	if (any(dtid >= uint2(FrameDim)))
		return;
	const float2 fullResUV = (dtid + .5) * RcpFrameDim;
	const uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(fullResUV);
#ifdef HALF_RES
	int2 px00 = (dtid >> 1) + (dtid & 1) - 1;
#else  // QUARTER_RES
	int2 px00 = (dtid >> 2) + (dtid & 2) / 2 - 1;
#endif
	int2 px10 = px00 + int2(1, 0);
	int2 px01 = px00 + int2(0, 1);
	int2 px11 = px00 + int2(1, 1);
	px00 = ClampHistoryPixelCoord(px00, eyeIndex);
	px10 = ClampHistoryPixelCoord(px10, eyeIndex);
	px01 = ClampHistoryPixelCoord(px01, eyeIndex);
	px11 = ClampHistoryPixelCoord(px11, eyeIndex);

	float4 d = float4(
		srcDepth.Load(int3(px00, RES_MIP)),
		srcDepth.Load(int3(px01, RES_MIP)),
		srcDepth.Load(int3(px10, RES_MIP)),
		srcDepth.Load(int3(px11, RES_MIP)));

	// note: edge-detection
	float mind = min4(d);
	float maxd = max4(d);
	float diffd = maxd - mind;
	float avg = dot(d, 0.25.xxxx);
	bool d_edge = (diffd / avg) >= 0.1;

	float ao;
#ifdef GI
	float4 y;
	float2 coCg;
#	ifdef GI_SPECULAR
	float4 giSpecular;
#	endif
#endif

	[branch] if (d_edge)
	{
		float bgdepth = srcDepth[dtid];

		//note: depth weighing from https://www.ppsloan.org/publications/ProxyPG.pdf#page=5
		float4 dd = abs(d - bgdepth);
		float4 w = 1.0 / (dd + 0.00001);
		float sumw = w.x + w.y + w.z + w.w;

		ao = BLEND_WEIGHT(srcAo[px00], srcAo[px01], srcAo[px10], srcAo[px11], w, sumw);
#ifdef GI
		y = BLEND_WEIGHT(srcIlY[px00], srcIlY[px01], srcIlY[px10], srcIlY[px11], w, sumw);
		coCg = BLEND_WEIGHT(srcIlCoCg[px00], srcIlCoCg[px01], srcIlCoCg[px10], srcIlCoCg[px11], w, sumw);
#	ifdef GI_SPECULAR
		giSpecular = BLEND_WEIGHT(srcGiSpecular[px00], srcGiSpecular[px01], srcGiSpecular[px10], srcGiSpecular[px11], w, sumw);
#	endif
#endif
	}
	else
	{
		float2 uv = (dtid + .5) * RcpFrameDim * OUT_FRAME_DIM * RcpTexDim;
		float2 minUV = (ClampHistoryPixelCoord(int2(0, 0), eyeIndex) + 0.5) * RcpTexDim;
		float2 maxUV = (ClampHistoryPixelCoord(int2(OUT_FRAME_DIM), eyeIndex) + 0.5) * RcpTexDim;
		uv = clamp(uv, minUV, maxUV);
		ao = srcAo.SampleLevel(samplerLinearClamp, uv, 0);
#ifdef GI
		y = srcIlY.SampleLevel(samplerLinearClamp, uv, 0);
		coCg = srcIlCoCg.SampleLevel(samplerLinearClamp, uv, 0);
#	ifdef GI_SPECULAR
		giSpecular = srcGiSpecular.SampleLevel(samplerLinearClamp, uv, 0);
#	endif
#endif
	}

	outAo[dtid] = ao;
#ifdef GI
	outIlY[dtid] = y;
	outIlCoCg[dtid] = coCg;
#	ifdef GI_SPECULAR
	outGiSpecular[dtid] = giSpecular;
#	endif
#endif
}
