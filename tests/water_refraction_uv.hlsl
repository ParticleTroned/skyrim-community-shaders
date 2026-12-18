// Finite synthetic bounds let FXC prove some finite checks redundant.
#pragma warning(disable: 3577)
#define CSHADER
#include "Common/WaterRefraction.hlsli"

namespace FrameBuffer
{
	static float4 DynamicResolutionParams1;
	static float4 DynamicResolutionParams2;
#ifdef REVERSE_Z
	static const float4x4 CameraViewProjInverse[2] = {
		float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 1, 0, 0, 0, 1),
		float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 1, 0, 0, 0, 1)
	};
#else
	static const float4x4 CameraViewProjInverse[2] = {
		float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1),
		float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)
	};
#endif
}

struct RefractionInput
{
	float4 HPosition;
	float4 WPosition;
};

static float rawDepth;
static const float4 VPOSOffset = float4(1, 1, 0, 0);
static const float4 ReflectPlane[2] = { float4(0, 0, -1, 0.3), float4(0, 0, -1, 0.3) };
static const float4 FogParam = float4(0, 0, 256, 0);

// Controlled samples isolate coordinate selection from texture contents.
float GetRawScreenDepthWater(float2 position) { return rawDepth; }
float ResolveScreenDepthWater(float value)
{
#ifdef REVERSE_Z
	return 1.0 - value;
#else
	return value;
#endif
}

float2 SampleUV(RefractionInput input, float2 refractionUvRaw, float2 refractionMinUV, float2 refractionMaxUV, uint eyeIndex)
{
	float depth = 1;
	float4 distanceMul = 0;
	// WATER_REFRACTION_COORDINATES
	return refractionUV;
}

RWBuffer<uint> Output : register(u0);

[numthreads(320, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	uint eye = id.x % 2;
	uint scaleIndex = (id.x / 2) % 4;
	uint columnCase = (id.x / 8) % 5;
	uint coordinateCase = id.x / 40;
	const float invalid = asfloat(0x7fc00000u);
	const float infinity = asfloat(0x7f800000u);
	float scale = scaleIndex == 0 ? 1 : scaleIndex == 1 ? 0.77 :
	                                scaleIndex == 2     ? 0.5 :
	                                                      0.333;
	FrameBuffer::DynamicResolutionParams1 = float4(scale, scale, 0, 0);
	FrameBuffer::DynamicResolutionParams2 = float4(1 / scale, 1 / scale, 0, 0);
	float2 lo = 0, hi = 0;
	if (!WaterRefraction::TryGetUVBounds(float2(1024, 768) * scale, float2(1536, 1024) * scale, eye, lo, hi)) {
		InterlockedAdd(Output[0], 1);
		return;
	}
	float sceneDepth = columnCase == 0 ? 0.6 : columnCase == 1 ? 0.2 :
	                                       columnCase == 2     ? -0.1 :
	                                       columnCase == 3     ? invalid :
	                                                             infinity;
#ifdef REVERSE_Z
	rawDepth = 1 - sceneDepth;
#else
	rawDepth = sceneDepth;
#endif
	float2 projected = lerp(lo, hi, 0.25);
	float2 fallback = lerp(lo, hi, 0.75);
	if (coordinateCase == 1)
		projected = float2(-1, 2);
	if (coordinateCase == 2)
		projected = float2(2, -1);
	if (coordinateCase == 3 || coordinateCase == 6)
		projected.x = invalid;
	if (coordinateCase == 4)
		projected.y = infinity;
	if (coordinateCase == 5 || coordinateCase == 6)
		fallback.x = invalid;
	if (coordinateCase == 7) {
		projected.x = -infinity;
		fallback = float2(-1, 2);
	}
	RefractionInput input;
	input.HPosition = float4(fallback * scale, 0, 1);
	input.WPosition = float4(0, 0, 0.5, 1);
	float2 actual = SampleUV(input, projected, lo, hi, eye);
	bool useFallback = coordinateCase == 3 || coordinateCase == 4 || coordinateCase == 6 || coordinateCase == 7;
#if defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)
	useFallback = useFallback || columnCase != 0;
#endif
	float2 expected = projected;
	if (useFallback)
		expected = coordinateCase == 5 || coordinateCase == 6 ? (lo + hi) * 0.5 : fallback;
	expected = clamp(expected, lo, hi) * scale;
	if (!all(Finite::IsFinite(actual)) || any(abs(actual - expected) > 2e-7))
		InterlockedAdd(Output[0], 1);
}
