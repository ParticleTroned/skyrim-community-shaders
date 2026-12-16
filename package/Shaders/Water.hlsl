#include "Common/ReverseZ.hlsli"
#if defined(HORIZON_FIX)
#	include "Common/HorizonFix.hlsli"
#endif

#if defined(UNDERWATERMASK)

#	if defined(VSHADER)
struct VS_INPUT
{
	float4 Position: POSITION0;
};
#	endif

struct VS_OUTPUT
{
	float4 Position: SV_POSITION0;
};

#	ifdef VSHADER

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT vsout;

	float z = min(1, 1e-4 * max(0, input.Position.z - 70000)) * 0.5 + input.Position.z;
	vsout.Position = float4(input.Position.xy, z, 1);

	return vsout;
}
#	endif

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float4 Color: SV_Target0;
};

#	ifdef PSHADER
PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	psout.Color = 1;

	return psout;
}
#	endif

#else

#	include "Common/FrameBuffer.hlsli"
#	include "Common/Math.hlsli"
#	include "Common/MotionBlur.hlsli"
#	include "Common/Permutation.hlsli"
#	include "Common/Random.hlsli"
#	define ADAPTIVE_BALANCE_WATER_POINT_LIGHT_DATA
#	include "Common/Color.hlsli"
#	include "Common/IrradianceScale.hlsli"
#	undef ADAPTIVE_BALANCE_WATER_POINT_LIGHT_DATA

#	define WATER

#	if defined(SPECULAR) || defined(UNDERWATER)
// WADING is undefined in pixel builds (read from the descriptor): `defined(WADING)` there is always false.
#		define WADING_RT
#		if defined(PSHADER)
#			undef WADING
#		endif
#	endif

#	include "Common/SharedData.hlsli"

#	if defined(VSHADER)
struct VS_INPUT
{
#		if defined(SPECULAR) || defined(UNDERWATER) || defined(STENCIL) || defined(SIMPLE)
	float4 Position: POSITION0;
#			if defined(NORMAL_TEXCOORD)
	float2 TexCoord0: TEXCOORD0;
#			endif
#			if defined(VC)
	float4 Color: COLOR0;
#			endif
#		endif

#		if defined(LOD)
	float4 Position: POSITION0;
#			if defined(VC)
	float4 Color: COLOR0;
#			endif
#		endif
#		if defined(VR)
	uint InstanceID: SV_INSTANCEID;
#		endif  // VR
};
#	endif

struct VS_OUTPUT
{
#	if defined(SPECULAR) || defined(UNDERWATER)
	float4 HPosition: SV_POSITION0;
#		if !defined(UNIFIED_WATER)
	float4 FogParam: COLOR0;
#		endif
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
	float4 TexCoord2: TEXCOORD2;
#		if defined(WADING_RT) || defined(WADING) || (defined(FLOWMAP) && (defined(REFRACTIONS) || defined(BLEND_NORMALS))) || (defined(VERTEX_ALPHA_DEPTH) && defined(VC)) || ((defined(SPECULAR) && NUM_SPECULAR_LIGHTS == 0) && defined(FLOWMAP) /*!defined(NORMAL_TEXCOORD) && !defined(BLEND_NORMALS) && !defined(VC)*/)
	float4 TexCoord3: TEXCOORD3;
#		endif
#		if defined(FLOWMAP)
	nointerpolation float2 TexCoord4: TEXCOORD4;
#		endif
#		if NUM_SPECULAR_LIGHTS == 0
	float4 MPosition: TEXCOORD5;
#		endif
#	endif

#	if defined(SIMPLE)
	float4 HPosition: SV_POSITION0;
	float4 FogParam: COLOR0;
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
	float4 TexCoord2: TEXCOORD2;
	float4 MPosition: TEXCOORD5;
#	endif

#	if defined(LOD)
	float4 HPosition: SV_POSITION0;
	float4 FogParam: COLOR0;
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
#	endif

#	if defined(STENCIL)
	float4 HPosition: SV_POSITION0;
	float4 WorldPosition: POSITION1;
	float4 PreviousWorldPosition: POSITION2;
#	endif

	float4 NormalsScale: TEXCOORD8;
#	if defined(VR)
	float ClipDistance: SV_ClipDistance0;  // o11
	float CullDistance: SV_CullDistance0;  // p11
#	endif  // VR
};

#	ifdef VSHADER

cbuffer PerTechnique : register(b0)
{
#		if !defined(VR)
	float4 QPosAdjust[1] : packoffset(c0);
#		else
	float4 QPosAdjust[2] : packoffset(c0);
#		endif  // VR
};

cbuffer PerMaterial : register(b1)
{
	float4 VSFogParam : packoffset(c0);
	float4 VSFogNearColor : packoffset(c1);
	float4 VSFogFarColor : packoffset(c2);
	float4 NormalsScroll0 : packoffset(c3);
	float4 NormalsScroll1 : packoffset(c4);
	float4 NormalsScale : packoffset(c5);
};

cbuffer PerGeometry : register(b2)
{
#		if !defined(VR)
	row_major float4x4 World[1] : packoffset(c0);
	row_major float4x4 PreviousWorld[1] : packoffset(c4);
	row_major float4x4 WorldViewProj[1] : packoffset(c8);
	float3 ObjectUV : packoffset(c12);
	float4 CellTexCoordOffset : packoffset(c13);
#		else   // VR has 25 vs 13 entries
	row_major float4x4 World[2] : packoffset(c0);
	row_major float4x4 PreviousWorld[2] : packoffset(c8);
	row_major float4x4 WorldViewProj[2] : packoffset(c16);
	float3 ObjectUV : packoffset(c24);
	float4 CellTexCoordOffset : packoffset(c25);
#		endif  // VR
};

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;

	uint eyeIndex = Stereo::GetEyeIndexVS(
#		if defined(VR)
		input.InstanceID
#		endif
	);
	vsout.NormalsScale = NormalsScale;

	float4 inputPosition = float4(input.Position.xyz, 1.0);
	float4 worldPos = mul(World[eyeIndex], inputPosition);
	float4 worldViewPos = mul(WorldViewProj[eyeIndex], inputPosition);

	const bool reverseProjection = FrameBuffer::IsReverseProjection(eyeIndex);
	float heightMult = min((1.0 / 10000.0) * max(FrameBuffer::ToStandardClipZ(worldViewPos, reverseProjection) - 70000, 0), 1);

	vsout.HPosition.xy = worldViewPos.xy;
	vsout.HPosition.z = FrameBuffer::OffsetClipDepth(worldViewPos, heightMult * 0.5, reverseProjection).z;
	vsout.HPosition.w = worldViewPos.w;

#		if defined(HORIZON_FIX)
	float foldedDepth = vsout.HPosition.w * (reverseProjection ? 1.0 - HorizonFix::FoldedDepth : HorizonFix::FoldedDepth);
	vsout.HPosition.z = reverseProjection ? max(vsout.HPosition.z, foldedDepth) : min(vsout.HPosition.z, foldedDepth);
#		endif

#		if defined(STENCIL)
	vsout.WorldPosition = worldPos;
	vsout.PreviousWorldPosition = mul(PreviousWorld[eyeIndex], inputPosition);
#		else

#			if !defined(UNIFIED_WATER)
	float fogDistanceFactor = min(VSFogFarColor.w, pow(saturate(length(FrameBuffer::ToStandardClip(worldViewPos, reverseProjection)) * VSFogParam.y - VSFogParam.x), NormalsScale.w));
	vsout.FogParam.xyz = lerp(VSFogNearColor.xyz, VSFogFarColor.xyz, fogDistanceFactor);
	vsout.FogParam.w = fogDistanceFactor;
#			endif

	vsout.WPosition.xyz = worldPos.xyz;
	vsout.WPosition.w = length(worldPos.xyz);

#			if defined(LOD)
	float4 posAdjust =
		ObjectUV.x ? 0.0 : (QPosAdjust[eyeIndex].xyxy + worldPos.xyxy) / NormalsScale.xxyy;

	vsout.TexCoord1.xyzw = NormalsScroll0 + posAdjust;
#			else
#				if !defined(SPECULAR) || (NUM_SPECULAR_LIGHTS == 0)
	vsout.MPosition.xyzw = inputPosition.xyzw;
#				endif

	float2 posAdjust = worldPos.xy + QPosAdjust[eyeIndex].xy;

	float2 scrollAdjust1 = posAdjust / NormalsScale.xx;
	float2 scrollAdjust2 = posAdjust / NormalsScale.yy;
	float2 scrollAdjust3 = posAdjust / NormalsScale.zz;

#				if defined(UNIFIED_WATER) && defined(NORMAL_TEXCOORD)
	float2 cellShift = float2(floor(ObjectUV.z * 0.5), floor((ObjectUV.z - 1.0) * 0.5));
	float2 scaledUV = input.TexCoord0.xy * ObjectUV.z - cellShift;
#				endif

#				if !(defined(FLOWMAP) && (defined(REFRACTIONS) || defined(BLEND_NORMALS) || defined(DEPTH) || NUM_SPECULAR_LIGHTS == 0))
#					if defined(NORMAL_TEXCOORD)
	float3 normalsScale = 0.001 * NormalsScale.xyz;
	if (ObjectUV.x) {
		scrollAdjust1 = input.TexCoord0.xy / normalsScale.xx;
		scrollAdjust2 = input.TexCoord0.xy / normalsScale.yy;
		scrollAdjust3 = input.TexCoord0.xy / normalsScale.zz;
	}
#					else
	if (ObjectUV.x) {
		scrollAdjust1 = 0.0;
		scrollAdjust2 = 0.0;
		scrollAdjust3 = 0.0;
	}
#					endif
#				endif

	vsout.TexCoord1 = 0.0;
	vsout.TexCoord2 = 0.0;
#				if defined(WADING_RT)
	vsout.TexCoord3 = 0.0;
#				endif
#				if defined(FLOWMAP)
#					if !(((defined(SPECULAR) || NUM_SPECULAR_LIGHTS == 0) || (defined(UNDERWATER) && defined(REFRACTIONS))) && !defined(NORMAL_TEXCOORD))
#						if defined(BLEND_NORMALS)
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = NormalsScroll0.zw + scrollAdjust2;
	vsout.TexCoord2.xy = NormalsScroll1.xy + scrollAdjust3;
#						else
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = 0.0;
	vsout.TexCoord2.xy = 0.0;
#						endif
#					endif
#					if !defined(NORMAL_TEXCOORD)
	vsout.TexCoord3 = 0.0;
#					elif defined(WADING)
#						if defined(UNIFIED_WATER)
	float2 wadingUV = (input.TexCoord0.xy - 0.5f) * 0.5f;
	vsout.TexCoord2.zw = (CellTexCoordOffset.xy + wadingUV) / ObjectUV.xy;
	vsout.TexCoord3.xy = CellTexCoordOffset.zw + wadingUV;
#						else
	vsout.TexCoord2.zw = ((-0.5 + input.TexCoord0.xy) * 0.1 + CellTexCoordOffset.xy) +
	                     float2(CellTexCoordOffset.z, -CellTexCoordOffset.w + ObjectUV.x) / ObjectUV.xx;
	vsout.TexCoord3.xy = -0.25 + (input.TexCoord0.xy * 0.5 + ObjectUV.yz);
#						endif
	vsout.TexCoord3.zw = input.TexCoord0.xy;
#					elif (defined(REFRACTIONS) || NUM_SPECULAR_LIGHTS == 0 || defined(BLEND_NORMALS))
#						if defined(UNIFIED_WATER)
	float2 dims = float2(ObjectUV.x, ObjectUV.y);
	vsout.TexCoord2.zw = (CellTexCoordOffset.xy + scaledUV) / dims;
	vsout.TexCoord3.xy = CellTexCoordOffset.zw + scaledUV;
	vsout.TexCoord3.zw = scaledUV;
#						else
	vsout.TexCoord2.zw = (CellTexCoordOffset.xy + input.TexCoord0.xy) / ObjectUV.xx;
	vsout.TexCoord3.xy = CellTexCoordOffset.zw + input.TexCoord0.xy;
	vsout.TexCoord3.zw = input.TexCoord0.xy;
#						endif
#					endif
	vsout.TexCoord4 = ObjectUV.xy;
#				else
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = NormalsScroll0.zw + scrollAdjust2;
	vsout.TexCoord2.xy = NormalsScroll1.xy + scrollAdjust3;
	vsout.TexCoord2.z = worldViewPos.w;
	vsout.TexCoord2.w = 0;
#					if (defined(WADING) || (defined(VERTEX_ALPHA_DEPTH) && defined(VC)))
	vsout.TexCoord3 = 0.0;
#						if (defined(NORMAL_TEXCOORD) && ((!defined(BLEND_NORMALS) && !defined(VERTEX_ALPHA_DEPTH)) || defined(WADING)))
	vsout.TexCoord3.xy = input.TexCoord0;
#						endif
#						if defined(VERTEX_ALPHA_DEPTH) && defined(VC)
	vsout.TexCoord3.z = input.Color.w;
#						endif
#					endif
#				endif
#			endif
#		endif

#		ifdef VR
	Stereo::VR_OUTPUT VRout = Stereo::GetVRVSOutput(vsout.HPosition, eyeIndex);
	vsout.HPosition = VRout.VRPosition;
	vsout.ClipDistance.x = VRout.ClipDistance;
	vsout.CullDistance.x = VRout.CullDistance;
#		endif  // VR
	return vsout;
}

#	endif

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
#	if defined(UNDERWATER) || defined(SIMPLE) || defined(LOD) || defined(SPECULAR)
	float4 Lighting: SV_Target0;
#	endif

#	if defined(STENCIL)
	float4 WaterMask: SV_Target0;
	float2 MotionVector: SV_Target1;
#	endif
};

#	ifdef PSHADER

#		if defined(REFRACTIONS)
#			include "Common/LightingMath.hlsli"
#			include "Common/WaterDistanceFade.hlsli"
#			include "Common/WaterRefraction.hlsli"
#			include "Common/WaterShallowSurface.hlsli"
#		endif

SamplerState ReflectionSampler : register(s0);
SamplerState RefractionSampler : register(s1);
SamplerState DisplacementSampler : register(s2);
SamplerState CubeMapSampler : register(s3);
SamplerState Normals01Sampler : register(s4);
SamplerState Normals02Sampler : register(s5);
SamplerState Normals03Sampler : register(s6);
SamplerState DepthSampler : register(s7);
SamplerState FlowMapSampler : register(s8);
SamplerState FlowMapNormalsSampler : register(s9);
SamplerState SSRReflectionSampler : register(s10);
SamplerState RawSSRReflectionSampler : register(s11);

Texture2D<float4> ReflectionTex : register(t0);
Texture2D<float4> RefractionTex : register(t1);
Texture2D<float4> DisplacementTex : register(t2);
TextureCube<float4> CubeMapTex : register(t3);
Texture2D<float4> Normals01Tex : register(t4);
Texture2D<float4> Normals02Tex : register(t5);
Texture2D<float4> Normals03Tex : register(t6);
Texture2D<float4> DepthTex : register(t7);
Texture2D<float4> FlowMapTex : register(t8);
Texture2D<float4> FlowMapNormalsTex : register(t9);
Texture2D<float4> SSRReflectionTex : register(t10);
Texture2D<float4> RawSSRReflectionTex : register(t11);

cbuffer PerTechnique : register(b0)
{
#		if !defined(VR)
	float4 VPOSOffset : packoffset(c0);    // inverse main render target width and height in xy, 0 in zw
	float4 PosAdjust[1] : packoffset(c1);  // inverse framebuffer range in w
	float4 CameraDataWater : packoffset(c2);
	float4 SunDir : packoffset(c3);
	float4 SunColor : packoffset(c4);
#		else
	float4 VPOSOffset : packoffset(c0);    // inverse main render target width and height in xy, 0 in zw
	float4 PosAdjust[2] : packoffset(c1);  // inverse framebuffer range in w
	float4 CameraDataWater : packoffset(c3);
	float4 SunDir : packoffset(c4);
	float4 SunColor : packoffset(c5);
#		endif
}

cbuffer PerMaterial : register(b1)
{
	float4 ShallowColor : packoffset(c0);
	float4 DeepColor : packoffset(c1);
	float4 ReflectionColor : packoffset(c2);
	float4 FresnelRI : packoffset(c3);    // Fresnel amount in x, specular power in z
	float4 BlendRadius : packoffset(c4);  // flowmap scale in y, specular radius in z
	float4 VarAmounts : packoffset(c5);   // Sun specular power in x, reflection amount in y, alpha in z, refraction magnitude in w
	float4 NormalsAmplitude : packoffset(c6);
	float4 WaterParams : packoffset(c7);   // noise falloff in x, reflection magnitude in y, sun sparkle power in z, framebuffer range in w
	float4 FogNearColor : packoffset(c8);  // above water fog amount in w
	float4 FogFarColor : packoffset(c9);
	float4 FogParam : packoffset(c10);      // above water fog distance far in z, above water fog range in w
	float4 DepthControl : packoffset(c11);  // depth reflections factor in x, depth refractions factor in y, depth normals factor in z, depth specular lighting factor in w
	float4 SSRParams : packoffset(c12);     // fWaterSSRIntensity in x, fWaterSSRBlurAmount in y, inverse main render target width and height in zw
	float4 SSRParams2 : packoffset(c13);    // fWaterSSRNormalPerturbationScale in x
}

cbuffer PerGeometry : register(b2)
{
#		if !defined(VR)
	float4x4 TextureProj[1] : packoffset(c0);
	float4 ReflectPlane[1] : packoffset(c4);
	float4 ProjData : packoffset(c5);
	float4 LightPos[8] : packoffset(c6);
	float4 LightColor[8] : packoffset(c14);
#		else
	float4x4 TextureProj[2] : packoffset(c0);
	float4 ReflectPlane[2] : packoffset(c8);
	float4 ProjData : packoffset(c10);
	// The native VR buffer reserves c11 for the light count before the two arrays.
	float4 LightPos[8] : packoffset(c12);
	float4 LightColor[8] : packoffset(c20);
#		endif  //VR
}

#		if defined(VR)
/**
Calculates the depthMultiplier as used in Water.hlsl

VR appears to require use of CameraProjInverse and does not use ProjData
@param uv UV coords to convert
@param depth The legacy-adjusted standard depth
@param eyeIndex The eyeIndex; 0 is left, 1 is right
@returns depthMultiplier
*/
float CalculateDepthMultFromUV(float2 uv, float depth, uint eyeIndex = 0)
{
	float4 temp;
	temp.xy = (uv * 2 - 1);
	// The eye inverse uses native depth; retain the legacy water adjustment.
	temp.z = FrameBuffer::IsReverseProjection(eyeIndex) ? 1.0 - depth : depth;
	temp.w = 1;
	temp = mul(FrameBuffer::CameraProjInverse[eyeIndex], temp.xyzw);
	temp.xyz /= temp.w;
	return length(temp.xyz);
}
#		endif  // VR

#		define SampColorSampler Normals01Sampler
#		define LinearSampler Normals01Sampler

#		if defined(SKYLIGHTING)
#			include "Skylighting/Skylighting.hlsli"
#		endif

#		include "Common/ShadowSampling.hlsli"

#		if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
#			if defined(FLOWMAP)

/**
 * Structure containing complete flowmap information
 */
struct FlowmapData
{
	float4 color;       // Raw flowmap color (R=flow_x, G=flow_y, B=flow_strength, A=flow_mask)
	float2 flowVector;  // Flow vector (coordinate space depends on source function)
};

/**
 * Gets raw flowmap data before UV-space coordinate transformation
 *
 * @param input Pixel shader input containing texture coordinates
 * @param uvShift UV offset for sampling the flowmap texture
 * @return FlowmapData with raw components:
 *         - color: Raw flowmap texture sample (RG=rotation, B=strength, A=mask)
 *         - flowVector: Base flow vector before any coordinate transformation
 *                      Ready for direct application of rotation matrix for world positioning
 *
 * @details This function provides flowmap data in its original coordinate space, suitable
 *          for world-space positioning effects (like ripple movement). The flowVector has
 *          NOT been transformed for UV-space normal sampling - that transformation is only
 *          applied in GetFlowmapDataUV() which uses transpose for UV coordinate perturbation.
 *
 *          Use this function when you need to apply the rotation matrix directly for
 *          world-space effects without needing to reverse any existing transformations.
 *
 * @see GetFlowmapDataUV() for UV-space normal sampling (applies transpose transformation)
 */
FlowmapData GetFlowmapDataTextureSpace(PS_INPUT input, float2 uvShift)
{
	FlowmapData data;
	data.color = FlowMapTex.SampleLevel(FlowMapSampler, input.TexCoord2.zw + uvShift, 0);
	data.flowVector = (64 * input.TexCoord3.xy) * sqrt(1.01 - data.color.z);
	// NOTE: flowVector is NOT transformed yet - this is the raw vector before rotation matrix
	return data;
}
/**
 * Samples flowmap texture and calculates UV-space flow data for texture sampling
 *
 * @param input Pixel shader input containing texture coordinates and world position data
 * @param uvShift UV offset for sampling the flowmap texture (used for animation/variation)
 * @return FlowmapData Complete flowmap information with UV-space flow vector
 *
 * @details This function:
 *          - Samples the flowmap texture at the specified UV coordinates
 *          - Decodes flow direction from RG channels (remapped from [0,1] to [-1,1])
 *          - Calculates flow strength using the blue channel with sqrt falloff
 *          - Applies transpose rotation matrix to transform flow direction to UV space
 *          - Scales flow vector by world position and strength factors
 *
 * @note Flowmap format:
 *       - Red channel: Flow direction X component (0.5 = no flow, 0/1 = negative/positive flow)
 *       - Green channel: Flow direction Y component (0.5 = no flow, 0/1 = negative/positive flow)
 *       - Blue channel: Flow strength (0 = no flow, 1 = maximum flow)
 *       - Alpha channel: Flow mask/intensity multiplier
 */
FlowmapData GetFlowmapDataUV(PS_INPUT input, float2 uvShift)
{
	FlowmapData data = GetFlowmapDataTextureSpace(input, uvShift);
	float2 flowSinCos = data.color.xy * 2 - 1;
	float2x2 flowRotationMatrix = float2x2(flowSinCos.x, flowSinCos.y, -flowSinCos.y, flowSinCos.x);
	data.flowVector = mul(transpose(flowRotationMatrix), data.flowVector);
	return data;
}
// ----------------------------------------------------------------
// Flowmap Parallax Functions
// ----------------------------------------------------------------

/**
 * Samples height from flowmap texture using the same 4-sample blend as flowmap normals
 * This ensures height transitions match the normal transitions exactly
 *
 * @param input PS_INPUT for flowmap coordinate access
 * @param normalMul The blend weights from the flowmap system (same as used for normals)
 * @param uvShift The UV shift value (1 / (128 * flowmapDimensions))
 * @param mipLevel Mip level for texture sampling
 */
float GetFlowmapHeightBlended(PS_INPUT input, float2 normalMul, float2 uvShift, float mipLevel)
{
	// Sample height using the EXACT same UV computation as GetFlowmapNormal
	// This ensures the height blending matches the normal blending perfectly

	// Sample 0: uvShift, multiplier=9.92, offset=0
	FlowmapData flowData0 = GetFlowmapDataUV(input, uvShift);
	float2 uv0 = 0 + (flowData0.flowVector - float2(9.92 * ((0.001 * ReflectionColor.w) * flowData0.color.w), 0));
	float height0 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv0, mipLevel).w;

	// Sample 1: float2(0, uvShift.y), multiplier=10.64, offset=0.27
	FlowmapData flowData1 = GetFlowmapDataUV(input, float2(0, uvShift.y));
	float2 uv1 = 0.27 + (flowData1.flowVector - float2(10.64 * ((0.001 * ReflectionColor.w) * flowData1.color.w), 0));
	float height1 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv1, mipLevel).w;

	// Sample 2: 0.0.xx, multiplier=8, offset=0
	FlowmapData flowData2 = GetFlowmapDataUV(input, 0.0.xx);
	float2 uv2 = 0 + (flowData2.flowVector - float2(8 * ((0.001 * ReflectionColor.w) * flowData2.color.w), 0));
	float height2 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv2, mipLevel).w;

	// Sample 3: float2(uvShift.x, 0), multiplier=8.48, offset=0.62
	FlowmapData flowData3 = GetFlowmapDataUV(input, float2(uvShift.x, 0));
	float2 uv3 = 0.62 + (flowData3.flowVector - float2(8.48 * ((0.001 * ReflectionColor.w) * flowData3.color.w), 0));
	float height3 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv3, mipLevel).w;

	// Use the EXACT same blending formula as flowmap normals
	float blendedHeight =
		normalMul.y * (normalMul.x * height2 + (1 - normalMul.x) * height3) +
		(1 - normalMul.y) * (normalMul.x * height1 + (1 - normalMul.x) * height0);

	return blendedHeight;
}

// Keep this for compatibility - just forwards to the proper function
float GetFlowmapHeightBarycentric(PS_INPUT input, float2 flowmapDimensions, float2 baseUV, float mipLevel)
{
	// This is now unused - we use GetFlowmapHeightBlended directly
	return FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, baseUV, mipLevel).w;
}

/**
 * Computes mip level from continuous (non-flowmapped) UVs.
 * Flow-rotated UVs have discontinuous ddx/ddy and must not be used for LOD.
 */
float GetFlowmapMipLevel(float2 baseUV)
{
	float2 textureDims;
	FlowMapNormalsTex.GetDimensions(textureDims.x, textureDims.y);

	float2 texCoordsPerSize = baseUV * textureDims;
	float2 dxSize = ddx(texCoordsPerSize);
	float2 dySize = ddy(texCoordsPerSize);
	float2 dTexCoords = dxSize * dxSize + dySize * dySize;
	float minTexCoordDelta = max(dTexCoords.x, dTexCoords.y);
	return max(0.5 * log2(minTexCoordDelta), 0);
}

/**
 * Samples height from flowmap texture (riverflow.dds alpha channel)
 * Uses the same UV calculation as GetFlowmapNormal for consistency
 */

/**
 * Generates flowmap-based normal (no parallax - flowmap normals are not parallax-shifted).
 * Mip LOD uses non-flowmapped TexCoord3 derivatives - flow-rotated UVs break hardware/manual
 * mip selection (stuck mip 0 shimmer, or excessive LOD + UV shrink that flattens normals).
 */
float3 GetFlowmapNormal(PS_INPUT input, float2 uvShift, float multiplier, float offset, float2 dx, float2 dy)
{
	FlowmapData flowData = GetFlowmapDataUV(input, uvShift);
	float2 uv = offset + (flowData.flowVector - float2(multiplier * ((0.001 * ReflectionColor.w) * flowData.color.w), 0));

	// Match UV footprint: flowVector scales by this (see GetFlowmapDataTextureSpace)
	float flowStrength = sqrt(1.01 - flowData.color.z);
	float mipScale = exp2(SharedData::MipBias) * flowStrength;

	return float3(FlowMapNormalsTex.SampleGrad(FlowMapNormalsSampler, uv, dx * mipScale, dy * mipScale).xy, flowData.color.z);
}

/**
 * Gets flowmap data with world-space flow vector for positioning effects
 *
 * @param input Pixel shader input containing texture coordinates
 * @param uvShift UV offset for flowmap sampling (used for animation phases)
 * @return FlowmapData Complete flowmap information with world-space flow vector
 *
 * @details This function:
 *          - Samples raw flowmap data (before UV-space transformations)
 *          - Decodes flow direction from flowmap RG channels
 *          - Applies component-wise directional transformation
 *          - Returns complete flowmap data with world-space flow vector
 *
 * @note Use this for effects that need to move with water current (ripples, debris, foam, etc.)
 *       For UV-space normal sampling, use GetFlowmapDataUV() instead
 */
FlowmapData GetFlowmapDataWorldSpace(PS_INPUT input, float2 uvShift)
{
	FlowmapData data = GetFlowmapDataTextureSpace(input, uvShift);
	float2 flowDirection = -(data.color.xy * 2 - 1);    // Decode direction with 180° correction
	data.flowVector = data.flowVector * flowDirection;  // Transform to world space
	return data;
}

/**
 * Converts existing texture-space flowmap data to world-space (avoids duplicate sampling)
 *
 * @param textureSpaceData FlowmapData from GetFlowmapDataTextureSpace()
 * @return FlowmapData Complete flowmap data with world-space flow vector
 *
 * @note Use this overload when you already have texture-space flowmap data to avoid duplicate texture sampling
 */
FlowmapData GetFlowmapDataWorldSpace(FlowmapData textureSpaceData)
{
	FlowmapData data = textureSpaceData;
	float2 flowDirection = -(data.color.xy * 2 - 1);    // Decode direction with 180° correction
	data.flowVector = data.flowVector * flowDirection;  // Transform to world space
	return data;
}
#			endif

#			if defined(LOD)
#				undef WATER_EFFECTS
#				undef WETNESS_EFFECTS
#			endif

#			if defined(WETTERNESS)
#				define CS_WETNESS_SETTINGS SharedData::wetternessSettings
#				include "Wetterness/Wetterness.hlsli"
#				define CS_GET_FLOW_AWARE_RIPPLE_OFFSET(flowVector, flowStrength, timingScale, flowMultiplier, uvWorldScale) Wetterness::GetFlowAwareRippleOffset(flowVector, flowStrength, timingScale, flowMultiplier, uvWorldScale)
#				define CS_GET_RAIN_DROPS(worldPos, time, normal, strength) Wetterness::GetRainDrops(worldPos, time, normal, strength)
#				define CS_REORIENT_NORMAL(n1, n2) Wetterness::ReorientNormal(n1, n2)
#				define CS_GET_DEBUG_WETNESS_COLOR_SPECULAR(rippleInfo, rippleMultiplier, splashMultiplier) Wetterness::GetDebugWetnessColorSpecular(rippleInfo, rippleMultiplier, splashMultiplier)
#				define CS_GET_DEBUG_WETNESS_COLOR_UNDERWATER(rippleInfo, rippleMultiplier, splashMultiplier) Wetterness::GetDebugWetnessColorUnderwater(rippleInfo, rippleMultiplier, splashMultiplier)
#				define CS_GET_DEBUG_WETNESS_COLOR_STANDARD(rippleInfo, rippleMultiplier, splashMultiplier) Wetterness::GetDebugWetnessColorStandard(rippleInfo, rippleMultiplier, splashMultiplier)
#				if defined(DEBUG_WETTERNESS) || defined(DEBUG_WETNESS_EFFECTS)
#					define CS_DEBUG_WETNESS
#				endif
#			elif defined(WETNESS_EFFECTS)
#				define CS_WETNESS_SETTINGS SharedData::wetnessEffectsSettings
#				include "WetnessEffects/WetnessEffects.hlsli"
#				define CS_GET_FLOW_AWARE_RIPPLE_OFFSET(flowVector, flowStrength, timingScale, flowMultiplier, uvWorldScale) WetnessEffects::GetFlowAwareRippleOffset(flowVector, flowStrength, timingScale, flowMultiplier, uvWorldScale)
#				define CS_GET_RAIN_DROPS(worldPos, time, normal, strength) WetnessEffects::GetRainDrops(worldPos, time, normal, strength)
#				define CS_REORIENT_NORMAL(n1, n2) WetnessEffects::ReorientNormal(n1, n2)
#				define CS_GET_DEBUG_WETNESS_COLOR_SPECULAR(rippleInfo, rippleMultiplier, splashMultiplier) WetnessEffects::GetDebugWetnessColorSpecular(rippleInfo, rippleMultiplier, splashMultiplier)
#				define CS_GET_DEBUG_WETNESS_COLOR_UNDERWATER(rippleInfo, rippleMultiplier, splashMultiplier) WetnessEffects::GetDebugWetnessColorUnderwater(rippleInfo, rippleMultiplier, splashMultiplier)
#				define CS_GET_DEBUG_WETNESS_COLOR_STANDARD(rippleInfo, rippleMultiplier, splashMultiplier) WetnessEffects::GetDebugWetnessColorStandard(rippleInfo, rippleMultiplier, splashMultiplier)
#				if defined(DEBUG_WETNESS_EFFECTS)
#					define CS_DEBUG_WETNESS
#				endif
#			endif

#			if defined(WATER_EFFECTS) && !defined(VC)
#				define WATER_PARALLAX
#				include "WaterEffects/WaterParallax.hlsli"
#			endif
#			if defined(VR) && (defined(WATER_PARALLAX) || defined(LIGHT_LIMIT_FIX))
#				include "Common/FoveatedShaderDetail.hlsli"
#			endif

#			if defined(DYNAMIC_CUBEMAPS)
#				include "DynamicCubemaps/DynamicCubemaps.hlsli"
#			endif

// Structure to return both normal and ripple/splash color information
struct WaterNormalData
{
	float3 normal;
	float4 rippleInfo;  // xyz = scaled ripple normal (normalized normal * intensity), w = splash effect intensity
};

#			if defined(VR) && (defined(WATER_PARALLAX) || defined(LIGHT_LIMIT_FIX))
float GetVRWaterFoveatedDetailWeight(float foveationMode, float2 eyeUv, uint eyeIndex)
{
	float2 centerOffset = eyeIndex == 0 ? SharedData::VRFoveationCenterOffsets.xy : SharedData::VRFoveationCenterOffsets.zw;
	return FoveatedEvaluateShaderDetailWeight(
		foveationMode,
		eyeUv,
		SharedData::VRFoveationData0.x,
		SharedData::VRFoveationData0.y,
		SharedData::VRFoveationData0.z,
		centerOffset);
}
#			endif

#			if defined(VR) && defined(WATER_PARALLAX)
float GetVRWaterParallaxDetailWeight(float2 eyeUv, uint eyeIndex)
{
	return GetVRWaterFoveatedDetailWeight(SharedData::VRFoveationModes.y, eyeUv, eyeIndex);
}
#			endif

WaterNormalData GetWaterNormal(PS_INPUT input, float distanceFactor, float normalsDepthFactor, float3 viewDirection, float depth, uint eyeIndex, float waterParallaxDetailWeight)
{
	WaterNormalData result;
	result.rippleInfo = float4(0, 0, 0, 0);
	float3 normalScalesRcp = rcp(input.NormalsScale.xyz);

#			if defined(WATER_PARALLAX)
	float2 parallaxOffset = WaterEffects::GetParallaxOffset(input, normalScalesRcp, waterParallaxDetailWeight);
#			endif

#			if defined(FLOWMAP)
#				if defined(UNIFIED_WATER)
	float2 flowmapDimensions = input.TexCoord4.xy;
#				else
	float2 flowmapDimensions = input.TexCoord4.xx;
#				endif
	float2 uvShift = 1 / (128 * flowmapDimensions);

	// Compute flowmap parallax and create parallaxed input for normal sampling
	PS_INPUT flowmapInput = input;
	float2 flowmapParallaxOffset = float2(0, 0);
#				if defined(WATER_PARALLAX) && !defined(LOD)
	float parallaxAmount = WaterEffects::GetFlowmapParallaxAmount(input, flowmapDimensions, viewDirection, waterParallaxDetailWeight);
	float2 parallaxDir = WaterEffects::GetFlowmapParallaxDirection(viewDirection);
	flowmapInput.TexCoord3.xy = input.TexCoord3.xy + parallaxAmount * parallaxDir;
	flowmapParallaxOffset = WaterEffects::GetFlowmapParallaxOffset(input, flowmapDimensions, viewDirection, normalScalesRcp, waterParallaxDetailWeight);
#				endif

	// Calculate cell blend weights using parallaxed input
	float2 normalMul = 0.5 + -(-0.5 + abs(frac(flowmapInput.TexCoord2.zw * (64 * flowmapDimensions)) * 2 - 1));

	// Same UV scale as flowVector before rotation - shared so all 4 blend samples use matching LOD
	float2 baseUV = 64 * flowmapInput.TexCoord3.xy;
	float2 flowNormalDx = ddx(baseUV);
	float2 flowNormalDy = ddy(baseUV);

	// Sample flowmap normals with parallax applied
	float3 flowmapNormal0 = GetFlowmapNormal(flowmapInput, uvShift, 9.92, 0, flowNormalDx, flowNormalDy);
	float3 flowmapNormal1 = GetFlowmapNormal(flowmapInput, float2(0, uvShift.y), 10.64, 0.27, flowNormalDx, flowNormalDy);
	float3 flowmapNormal2 = GetFlowmapNormal(flowmapInput, 0.0.xx, 8, 0, flowNormalDx, flowNormalDy);
	float3 flowmapNormal3 = GetFlowmapNormal(flowmapInput, float2(uvShift.x, 0), 8.48, 0.62, flowNormalDx, flowNormalDy);

	float2 flowmapNormalWeighted =
		normalMul.y * (normalMul.x * flowmapNormal2.xy + (1 - normalMul.x) * flowmapNormal3.xy) +
		(1 - normalMul.y) *
			(normalMul.x * flowmapNormal1.xy + (1 - normalMul.x) * flowmapNormal0.xy);
	float2 flowmapDenominator = sqrt(normalMul * normalMul + (1 - normalMul) * (1 - normalMul));
	float3 flowmapNormal =
		float3(((-0.5 + flowmapNormalWeighted) / (flowmapDenominator.x * flowmapDenominator.y)) *
				   max(0.4, normalsDepthFactor),
			0);
	flowmapNormal.z =
		sqrt(1 - flowmapNormal.x * flowmapNormal.x - flowmapNormal.y * flowmapNormal.y);
	float2 baseNormalUv = input.TexCoord1.xy;
#				if defined(WATER_PARALLAX)
	// Use flowmap-derived parallax offset for base normals
	baseNormalUv += flowmapParallaxOffset.xy * normalScalesRcp.x;
#				endif
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, baseNormalUv, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#			endif  // End of FLOWMAP block

#			if !defined(FLOWMAP)
#				if defined(WATER_PARALLAX)
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, input.TexCoord1.xy + parallaxOffset.xy * normalScalesRcp.x, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#				else
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, input.TexCoord1.xy, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#				endif
#			endif  // End of !FLOWMAP block
#			if defined(FLOWMAP) && !defined(BLEND_NORMALS)
#				ifdef DISABLE_FLOWMAP_NORMALS
	// FLOWMAP NORMALS DISABLED: Using only base normals (flow system still active for ripples/splashes)
	float3 finalNormal = normalize(normals1 + float3(0, 0, 1));
#				else
	// FLOWMAP NORMALS ENABLED: Blending flow-based normals with base normals
	float3 finalNormal = normalize(lerp(normals1 + float3(0, 0, 1), flowmapNormal, distanceFactor));
#				endif
#			elif !defined(LOD)

#				if defined(WATER_PARALLAX)
	float3 normals2 = Normals02Tex.SampleBias(Normals02Sampler, input.TexCoord1.zw + parallaxOffset.xy * normalScalesRcp.y, SharedData::MipBias).xyz * 2.0 - 1.0;
	float3 normals3 = Normals03Tex.SampleBias(Normals03Sampler, input.TexCoord2.xy + parallaxOffset.xy * normalScalesRcp.z, SharedData::MipBias).xyz * 2.0 - 1.0;
#				else
	float3 normals2 = Normals02Tex.SampleBias(Normals02Sampler, input.TexCoord1.zw, SharedData::MipBias).xyz * 2.0 - 1.0;
	float3 normals3 = Normals03Tex.SampleBias(Normals03Sampler, input.TexCoord2.xy, SharedData::MipBias).xyz * 2.0 - 1.0;
#				endif

	float3 blendedNormal = normalize(float3(0, 0, 1) + NormalsAmplitude.x * normals1 +
									 NormalsAmplitude.y * normals2 + NormalsAmplitude.z * normals3);
#				if defined(UNDERWATER)
	float3 finalNormal = blendedNormal;
#				else
	float3 finalNormal = normalize(lerp(float3(0, 0, 1), blendedNormal, normalsDepthFactor));
#				endif

#				if defined(FLOWMAP)
	float normalBlendFactor =
		normalMul.y * ((1 - normalMul.x) * flowmapNormal3.z + normalMul.x * flowmapNormal2.z) +
		(1 - normalMul.y) * (normalMul.x * flowmapNormal1.z + (1 - normalMul.x) * flowmapNormal0.z);
	finalNormal = normalize(lerp(normals1 + float3(0, 0, 1), normalize(lerp(finalNormal, flowmapNormal, normalBlendFactor)), distanceFactor));
#				endif
#			else
	float3 finalNormal =
		normalize(float3(0, 0, 1) + NormalsAmplitude.xxx * normals1);
#			endif

#			if defined(WADING_RT) || defined(WADING)
#				if defined(WADING_RT)
	const bool isWading = Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Wading;
#				else
	const bool isWading = true;
#				endif
	if (isWading) {
#				if defined(FLOWMAP)
		float2 displacementUv = input.TexCoord3.zw;
#				else
		float2 displacementUv = input.TexCoord3.xy;
#				endif
		float3 displacement = normalize(float3(NormalsAmplitude.w * (-0.5 + DisplacementTex.Sample(DisplacementSampler, displacementUv).zw),
			0.04));
		finalNormal = lerp(displacement, finalNormal, displacement.z);
	}
#			endif

#			if defined(WETTERNESS) || defined(WETNESS_EFFECTS)
	// Wetness Effects Debug System:
	// DEBUG_WETNESS_EFFECTS Color Legend:
	// - BRIGHT MAGENTA: Ripples, BRIGHT GREEN: Splashes, CYAN: Both effects
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);
#				if defined(WETTERNESS)
	[branch] if (inWorld && finalNormal.z > 0 && CS_WETNESS_SETTINGS.Raining > 0.0f && CS_WETNESS_SETTINGS.EnableRaindropFx)
	{
		float maxRainDropDistance = CS_WETNESS_SETTINGS.RaindropFxRange * CS_WETNESS_SETTINGS.RaindropFxRange * 3;
		float rainDropDistance = dot(input.WPosition.xyz, input.WPosition.xyz);
		[branch] if (rainDropDistance < maxRainDropDistance)
		{
#				endif
#				if defined(SKYLIGHTING)
#					if defined(VR)
			float3 positionMSSkylight = input.WPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz;
#					else
			float3 positionMSSkylight = input.WPosition.xyz;
#					endif
			sh2 skylightingSH = Skylighting::Sample(positionMSSkylight, float3(0, 0, 1));
			float skylighting = SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1));

			float skylightingWetness = saturate(skylighting);
			float wetnessOcclusion = inWorld ? skylightingWetness * skylightingWetness : 0;
#				else
	float wetnessOcclusion = inWorld;
#				endif

			float4 raindropInfo = float4(0, 0, 1, 0);
#				if !defined(WETTERNESS)
			float maxRainDropDistance = CS_WETNESS_SETTINGS.RaindropFxRange * CS_WETNESS_SETTINGS.RaindropFxRange * 3;
			float rainDropDistance = dot(input.WPosition.xyz, input.WPosition.xyz);
#				endif
			float distanceFadeout = saturate((1 - saturate(rainDropDistance / maxRainDropDistance)) * 3);
			if (finalNormal.z > 0 && CS_WETNESS_SETTINGS.Raining > 0.0f && CS_WETNESS_SETTINGS.EnableRaindropFx &&
				(rainDropDistance < maxRainDropDistance) && wetnessOcclusion > 0.05) {
				float rippleStrengthModifier = (wetnessOcclusion * wetnessOcclusion) * distanceFadeout;
				float3 rippleWPosition = input.WPosition.xyz + finalNormal * 16;
#				if defined(WATER_PARALLAX)
				rippleWPosition.xy += parallaxOffset;
#				endif
#				if defined(FLOWMAP)
				// Flow-following ripple enhancement: Makes raindrops follow water current
				FlowmapData worldFlowData = GetFlowmapDataWorldSpace(input, float2(0, 0));

				// Calculate flow-aware ripple offset using centralized timing logic
				// Parameters: avgFlowmapMultiplier=9.26 (average of GetWaterNormal flowmap normal multipliers: 9.92, 10.64, 8, 8.48)
				// uvToWorldScale=0.125 (1/8 - relates to 64× texture coordinate scaling factor)
				float2 flowOffset = CS_GET_FLOW_AWARE_RIPPLE_OFFSET(
					worldFlowData.flowVector,
					worldFlowData.color.w,      // Flow strength from flowmap alpha
					0.001 * ReflectionColor.w,  // Reflection timing scale (matches GetFlowmapNormal)
					9.26,                       // Average flowmap normal multiplier
					0.125                       // UV-to-world scale factor (1/8)
				);

				rippleWPosition.xy += flowOffset;
#				endif
				raindropInfo = CS_GET_RAIN_DROPS(rippleWPosition + FrameBuffer::CameraPosAdjust[eyeIndex].xyz, CS_WETNESS_SETTINGS.Time, finalNormal, rippleStrengthModifier);

				// Calculate ripple and splash color intensities
				float rippleIntensity = length(raindropInfo.xy) * rippleStrengthModifier;
				float splashIntensity = raindropInfo.w * distanceFadeout;

				// Store ripple and splash information for color effects
				result.rippleInfo.xyz = raindropInfo.xyz * rippleIntensity;
				result.rippleInfo.w = splashIntensity;
			}
			if (any(raindropInfo.xyz != float3(0, 0, 1))) {
				float3 rippleNormal = normalize(raindropInfo.xyz);
				finalNormal = CS_REORIENT_NORMAL(rippleNormal, finalNormal);
			}
#				if defined(WETTERNESS)
		}
	}
#				endif
#			endif

	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		float waveAmplitude = SharedData::waterAppearanceSettings.WaveAmplitude;
		if (waveAmplitude != 1.0)
			finalNormal = normalize(lerp(float3(0, 0, 1), finalNormal, waveAmplitude));
	}

	result.normal = finalNormal;
	return result;
}

// WaterData is a 5x5 grid centered on the camera; tile 12 is the current cell.
// The fade range is camera height above that cell's derived water plane, in game units.
// Fade 0 keeps the original computed reflection. Fade 1 applies Water Reflection Strength.
// The negative start means near-water views already receive partial slider influence.
static const uint WaterReflectionCenterWaterTile = 12;
static const float WaterReflectionHeightFadeStart = -12000.0;
static const float WaterReflectionHeightFadeEnd = 8000.0;

float GetWaterReflectionHeightFade(uint eyeIndex)
{
	float cameraRelativeWaterHeight = SharedData::WaterData[WaterReflectionCenterWaterTile].w;
#			if defined(VR)
	cameraRelativeWaterHeight += FrameBuffer::CameraPosAdjust[0].z - FrameBuffer::CameraPosAdjust[eyeIndex].z;
#			endif

	if (cameraRelativeWaterHeight <= WATER_HEIGHT_NO_TILE_SENTINEL) {
		return 1.0;
	}

	float cameraHeightAboveWater = max(-cameraRelativeWaterHeight, 0.0);
	return saturate(
		(cameraHeightAboveWater - WaterReflectionHeightFadeStart) /
		(WaterReflectionHeightFadeEnd - WaterReflectionHeightFadeStart));
}

float3 GetWaterSpecularColor(PS_INPUT input, float3 normal, float3 viewDirection,
	float distanceFactor, float refractionsDepthFactor, uint eyeIndex = 0)
{
	float3 specularColor = ReflectionColor.xyz * VarAmounts.y;
	bool hasEngineReflections = (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Reflections) != 0;
	bool useCubemap = (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Cubemap) != 0;
#			if defined(DYNAMIC_CUBEMAPS)
	// The engine flag controls its capture, not the available environment reflection.
	useCubemap = useCubemap || !hasEngineReflections;
	bool hasReflectionSource = true;
#			else
	bool hasReflectionSource = hasEngineReflections;
#			endif
	if (hasReflectionSource) {
		float3 finalSsrReflectionColor = 0.0.xxx;
		float ssrFraction = 0.0;
		float3 reflectionColor = 0.0.xxx;
		float3 R = reflect(viewDirection, WaterParams.y * normal + float3(0, 0, 1 - WaterParams.y));

		if (useCubemap) {
#			if defined(DYNAMIC_CUBEMAPS)
			if (SharedData::InInterior) {
				reflectionColor = DynamicCubemaps::EnvTexture.SampleLevel(CubeMapSampler, R, 0).xyz;
			} else {
#				if defined(SKYLIGHTING)
#					if defined(VR)
				float3 positionMSSkylight = input.WPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz;
#					else
				float3 positionMSSkylight = input.WPosition.xyz;
#					endif

				float skylightingFadeOut = Skylighting::GetHorizontalFadeOutFactor(positionMSSkylight);
				sh2 skylighting = Skylighting::GetUnoccludedProbe();
				[branch] if (skylightingFadeOut > 0.0)
					skylighting = Skylighting::Sample(Skylighting::ClampToArrayHeight(positionMSSkylight), R);
				sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(normal, -viewDirection, 0.0);

				float skylightingSpecular = saturate(Skylighting::EvaluateSpecular(skylighting, specularLobe, skylightingFadeOut));
#				else
				float skylightingSpecular = 1.0;
#				endif

				float3 specularIrradiance = 0.0;

				if (skylightingSpecular < 1.0) {
					specularIrradiance = Color::IrradianceToLinear(DynamicCubemaps::EnvTexture.SampleLevel(CubeMapSampler, R, 0).xyz);
				}

				float3 specularIrradianceReflections = 0.0;

				if (skylightingSpecular > 0.0) {
					bool useEngineCubemap = hasEngineReflections && !SharedData::HideSky;
#				if defined(VR)
					useEngineCubemap = useEngineCubemap && !(Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior);
#				endif
					float reflectionAmount = 0.0;
					if (useEngineCubemap) {
#				if defined(SKYLIGHTING)
						// The visibility floor must not let an exterior capture replace covered water.
						float minVisibility = saturate(SharedData::skylightingSettings.MinSpecularVisibility);
						float skyVisibility = minVisibility < 1.0 ? saturate((skylightingSpecular - minVisibility) / (1.0 - minVisibility)) : 1.0;
#				else
						float skyVisibility = 1.0;
#				endif
						reflectionAmount = saturate(length(input.WPosition.xyz) / 1024.0) * skyVisibility;
					}
					[branch] if (reflectionAmount < 1.0)
						specularIrradianceReflections = Color::IrradianceToLinear(DynamicCubemaps::EnvReflectionsTexture.SampleLevel(CubeMapSampler, R, 0).xyz);
					[branch] if (reflectionAmount > 0.0)
					{
						float3 engineReflection = Color::IrradianceToLinear(CubeMapTex.SampleLevel(CubeMapSampler, R, 0).xyz);
						specularIrradianceReflections = lerp(specularIrradianceReflections, engineReflection, reflectionAmount);
					}
				}

				reflectionColor = Color::IrradianceToGamma(lerp(specularIrradiance, specularIrradianceReflections, skylightingSpecular));
			}
#			else
			reflectionColor = CubeMapTex.SampleLevel(CubeMapSampler, R, 0).xyz;
#			endif
		} else {
#			if !defined(LOD) && NUM_SPECULAR_LIGHTS == 0
			float4 reflectionNormalRaw = float4((VarAmounts.w * refractionsDepthFactor) * normal.xy + input.MPosition.xy, input.MPosition.z, 1);
#			else
			float4 reflectionNormalRaw = float4(VarAmounts.w * normal.xy, 0, 1);
#			endif

			float4 reflectionNormal = mul(transpose(TextureProj[eyeIndex]), reflectionNormalRaw);
			reflectionColor = ReflectionTex.SampleLevel(ReflectionSampler, reflectionNormal.xy / reflectionNormal.ww, 0).xyz;
		}

#			if !defined(LOD) && NUM_SPECULAR_LIGHTS == 0
		if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Cubemap) {
			float pointingDirection = dot(viewDirection, R);
			float pointingAlignment = dot(reflect(viewDirection, float3(0, 0, 1)), R);
			float ssrAmount = min(pointingAlignment, pointingDirection);
			if (SSRParams.x > 0.0 && ssrAmount > 0.0) {
				float2 ssrReflectionUv = ((FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy) * SSRParams.zw) + 0.05 * normal.xy;
				float2 ssrReflectionUvDR = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(ssrReflectionUv);
				float4 ssrReflectionColorBlurred = SSRReflectionTex.Sample(SSRReflectionSampler, ssrReflectionUvDR);
				float4 ssrReflectionColorRaw = RawSSRReflectionTex.Sample(RawSSRReflectionSampler, ssrReflectionUvDR);
				float4 ssrReflectionColor = lerp(ssrReflectionColorBlurred, ssrReflectionColorRaw, ssrAmount * 0.7);

				finalSsrReflectionColor = max(0, ssrReflectionColor.xyz);
				ssrFraction = saturate(ssrReflectionColor.w * distanceFactor * ssrAmount);
			}
		}
#			endif

		float3 finalReflectionColor = Color::IrradianceToGamma(lerp(Color::IrradianceToLinear(reflectionColor), Color::IrradianceToLinear(finalSsrReflectionColor), ssrFraction));
		if (SharedData::lodBlendingSettings.WaterReflectionStrength < 0.0) {
			specularColor = finalReflectionColor;
		} else {
			float waterReflectionStrength = VarAmounts.y * SharedData::lodBlendingSettings.WaterReflectionStrength;
			waterReflectionStrength = lerp(1.0, waterReflectionStrength, GetWaterReflectionHeightFade(eyeIndex));
			waterReflectionStrength = saturate(waterReflectionStrength);
			specularColor = lerp(ReflectionColor.xyz, finalReflectionColor, waterReflectionStrength);
		}
	}
	return specularColor;
}

float GetRawScreenDepthWater(float2 screenPosition)
{
	return DepthTex.Load(float3(screenPosition, 0)).x;
}

float ResolveScreenDepthWater(float rawDepth)
{
#			if defined(VR)  // VR appears to use hard coded values
	return FrameBuffer::ToStandardDepth(rawDepth) * 1.01 + -0.01;
#			else
	return CameraDataWater.w / (DepthOrder::Reversed ? CameraDataWater.y + rawDepth * CameraDataWater.z : CameraDataWater.x - rawDepth * CameraDataWater.z);
#			endif
}

float GetScreenDepthWater(float2 screenPosition)
{
	return ResolveScreenDepthWater(GetRawScreenDepthWater(screenPosition));
}

float3 GetLdotN(float3 normal)
{
#			if defined(UNDERWATER)
	return 1;
#			else
	if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)
		return 1;
	return saturate(dot(SunDir.xyz, normal));
#			endif
}

float GetFresnelValue(float3 normal, float3 viewDirection)
{
#			if defined(UNDERWATER)
	float3 actualNormal = -normal;
#			else
	float3 actualNormal = normal;
#			endif
	float viewAngle = 1 - saturate(dot(-viewDirection, actualNormal));
	float vanillaFresnel = (1 - FresnelRI.x) * pow(viewAngle, 5) + FresnelRI.x;
	float fresnel = vanillaFresnel;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		fresnel = lerp(
			SharedData::waterAppearanceSettings.FresnelMin,
			SharedData::waterAppearanceSettings.FresnelMax,
			vanillaFresnel);
	}
	return fresnel;
}

#			if defined(UNIFIED_WATER)
float3 ApplyUnifiedWaterBaseTint(float3 baseColor)
{
	float tintStrength = saturate(SharedData::unifiedWaterSettings.WaterTintStrength);
	float3 tintedColor = baseColor;
	[branch] if (!(tintStrength <= 0.0))
	{
		float3 baseColorLinear = Color::SkyrimGammaToLinear(max(baseColor, 0.0.xxx));
		float3 tintColorLinear = Color::SkyrimGammaToLinear(saturate(SharedData::unifiedWaterSettings.WaterTintColor));
		tintedColor = Color::LinearToSkyrimGamma(lerp(baseColorLinear, tintColorLinear, tintStrength));
	}
	return tintedColor;
}
#			endif

float3 ApplyWaterAppearanceBrightness(float3 waterColor)
{
	float3 adjustedColor = waterColor;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		adjustedColor *= SharedData::waterAppearanceSettings.WaterBrightness;
	}
	return adjustedColor;
}

struct DiffuseOutput
{
	float3 refractionColor;
	float3 refractionDiffuseColor;
	float depth;
	float refractionMul;
	float3 refractedViewDirection;
	float skylightingDiffuse;
};

/** Retains the ordinary water colour when a usable refraction footprint is unavailable. */
DiffuseOutput GetWaterDiffuseColorWithoutRefraction(float3 normal, float3 viewDirection, float fresnel, float distantWaterFade)
{
	DiffuseOutput output;
	float3 baseWaterColor = lerp(Color::Water(ShallowColor.xyz), Color::Water(DeepColor.xyz), lerp(fresnel, 1.0, distantWaterFade));
#			if defined(UNIFIED_WATER)
	baseWaterColor = ApplyUnifiedWaterBaseTint(baseWaterColor);
#			endif
	output.refractionColor = baseWaterColor * GetLdotN(normal);
	output.refractionDiffuseColor = output.refractionColor;
	output.depth = 1;
	output.refractionMul = 1;
	output.refractedViewDirection = viewDirection;
	output.skylightingDiffuse = 1.0;
	return output;
}

DiffuseOutput GetWaterDiffuseColor(
	PS_INPUT input,
	float3 normal,
	float3 viewDirection,
	inout float4 distanceMul,
	float refractionsDepthFactor,
	float fresnel,
	uint eyeIndex,
	float noise,
	float depth,
	inout float distantWaterFade,
	float distanceFade)
{
#			if defined(REFRACTIONS)
	float2 refractionOffset = VarAmounts.w * refractionsDepthFactor * normal.xy;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		refractionOffset =
			VarAmounts.w *
			SharedData::waterAppearanceSettings.RefractionAmount *
			refractionsDepthFactor *
			normal.xy;
	}
	float4 refractionNormal = mul(
		transpose(TextureProj[eyeIndex]),
		float4(
			refractionOffset + input.MPosition.xy,
			input.MPosition.z,
			1));

	float2 refractionUvRaw = float2(refractionNormal.x, refractionNormal.w - refractionNormal.y) / refractionNormal.ww;
	refractionUvRaw = Stereo::ConvertToStereoUV(refractionUvRaw, eyeIndex);  // need to convert here for VR due to refractionNormal values

	uint2 refractionDimensions;
	RefractionTex.GetDimensions(refractionDimensions.x, refractionDimensions.y);
	float2 refractionMinUV;
	float2 refractionMaxUV;
	if (!WaterRefraction::TryGetUVBounds(
			float2(refractionDimensions) * FrameBuffer::DynamicResolutionParams1.xy,
			FrameBuffer::DynamicResolutionParams1.xy / VPOSOffset.xy,
			eyeIndex, refractionMinUV, refractionMaxUV))
		return GetWaterDiffuseColorWithoutRefraction(normal, viewDirection, fresnel, distantWaterFade);
	else {
		float2 fallbackRefractionUV = FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
		refractionUvRaw = WaterRefraction::ClampUV(refractionUvRaw, fallbackRefractionUV, refractionMinUV, refractionMaxUV);

		float3 refractionWorldPosition = input.WPosition.xyz;
		float refractionWaterColumnDepthUnits = -1.0;

#				if defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)
		float2 refractionScreenPosition = FrameBuffer::DynamicResolutionParams1.xy * (refractionUvRaw / VPOSOffset.xy);
		float refractionRawDepth = GetRawScreenDepthWater(refractionScreenPosition);
		float refractionDepth = ResolveScreenDepthWater(refractionRawDepth);
		float2 clipXY = Stereo::ConvertFromStereoUV(refractionUvRaw, eyeIndex) * float2(2, -2) + float2(-1, 1);
		float4 hit = mul(FrameBuffer::CameraViewProjInverse[eyeIndex], float4(clipXY, refractionRawDepth, 1));
		float3 sampledPosition;
		float4 sampledDistances;
		float sampledColumn;
		bool validColumn = WaterRefraction::TryGetColumn(hit, ReflectPlane[eyeIndex], FogParam.z, sampledPosition, sampledDistances, sampledColumn);
		if (validColumn && Finite::IsFinite(refractionDepth) && refractionDepth > 0.0 &&
			refractionRawDepth >= 0.0 && refractionRawDepth <= 1.0) {
			depth = refractionDepth;
			distanceMul = sampledDistances;
			refractionWorldPosition = sampledPosition;
			refractionWaterColumnDepthUnits = sampledColumn;
#					if defined(HORIZON_FIX)
			if (FrameBuffer::ToStandardDepth(refractionRawDepth) >= HorizonFix::EmptyDepthThreshold) {
				distanceMul = 1.0.xxxx;
				refractionWaterColumnDepthUnits = -1.0;
			}
#					endif
		} else {
			refractionUvRaw = fallbackRefractionUV;
		}
#				endif

		// The bounds already select the eye; inferring it again from a distorted UV can cross the seam.
		float2 refractionUV = FrameBuffer::DynamicResolutionParams1.xy *
		                      WaterRefraction::ClampUV(refractionUvRaw, fallbackRefractionUV, refractionMinUV, refractionMaxUV);
		float3 refractionColor = RefractionTex.Sample(RefractionSampler, refractionUV).xyz;
		distantWaterFade = WaterDistanceFade::RefractionWeight(distantWaterFade, distanceFade, refractionWaterColumnDepthUnits);
		float depthColorWeight = lerp(distanceMul.y, 1.0, distantWaterFade);
		float3 refractionDiffuseColor = lerp(Color::Water(ShallowColor.xyz), Color::Water(DeepColor.xyz), depthColorWeight);
#				if defined(UNIFIED_WATER)
		refractionDiffuseColor = ApplyUnifiedWaterBaseTint(refractionDiffuseColor);
#				endif
		float skylightingDiffuse = 1.0;

		if (!(Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)) {
#				if defined(SKYLIGHTING)
			float3 skylightingPosition = lerp(input.WPosition.xyz, refractionWorldPosition.xyz, noise * (1.0 - distantWaterFade));
			// Refraction fading stays anchored to the surface in the probe grid's shared eye space.
			float3 surfacePositionMSSkylight = input.WPosition.xyz;

#					if defined(VR)
			float3 positionMSSkylight = skylightingPosition + FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz;
			surfacePositionMSSkylight += FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz;
#					else
			float3 positionMSSkylight = skylightingPosition;
#					endif

			sh2 skylightingSH = Skylighting::SampleNoBias(positionMSSkylight);
			skylightingDiffuse = Skylighting::EvaluateDiffuse(skylightingSH, float3(0, 0, 1), Skylighting::GetFadeOutFactor(surfacePositionMSSkylight));

			float3 refractionDiffuseColorSkylight = Skylighting::MixDiffuse(skylightingDiffuse);
			refractionDiffuseColor = Color::LinearToSkyrimGamma(Color::SkyrimGammaToLinear(refractionDiffuseColor) * refractionDiffuseColorSkylight);
#				endif
		}

#				if defined(UNDERWATER)
		float refractionMul = 0;
#				else
		float refractionMul = 1 - pow(saturate((-distanceMul.x * FogParam.z + FogParam.z) / FogParam.w), FogNearColor.w);
#				endif

		DiffuseOutput output;
		output.refractionColor = refractionColor;
		output.refractionDiffuseColor = refractionDiffuseColor;
		output.depth = depth;
		output.refractionMul = refractionMul;
		output.refractedViewDirection = viewDirection;
#				if defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)
		output.refractedViewDirection = SafeNormalizeLighting(refractionWorldPosition.xyz - input.WPosition.xyz, viewDirection);
		if (distantWaterFade > 0.0)
			output.refractedViewDirection = SafeNormalizeLighting(lerp(output.refractedViewDirection, viewDirection, distantWaterFade), viewDirection);
#				endif
		output.skylightingDiffuse = skylightingDiffuse;
		return output;
	}
#			else
	return GetWaterDiffuseColorWithoutRefraction(normal, viewDirection, fresnel, distantWaterFade);
#			endif
}

float3 GetSunColor(float3 normal, float3 viewDirection)
{
#			if defined(UNDERWATER)
	return 0.0.xxx;
#			else
	if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)
		return 0.0.xxx;

	float3 reflectionDirection = reflect(viewDirection, normal);
	float reflectionMul = VarAmounts.x > 0 ? exp2(VarAmounts.x * log2(saturate(dot(reflectionDirection, SunDir.xyz)))) : 1.0;

	float llDirLightMult = (Color::UseLinearLightingColorAdjustments() && !SharedData::linearLightingSettings.isDirLightLinear) ? SharedData::linearLightingSettings.dirLightMult : 1.0f;
	float3 sunSpecular = reflectionMul * Color::DirectionalLight((SunColor.xyz * SunDir.w) / max(llDirLightMult, 1e-5), SharedData::linearLightingSettings.isDirLightLinear) * (1.0 - exp(-DeepColor.w)) * llDirLightMult;
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
		sunSpecular *= SharedData::waterAppearanceSettings.SunSpecularMultiplier;
	return sunSpecular * Color::MoonReflectionMultiplier();
#			endif
}
#		endif

#		if defined(LIGHT_LIMIT_FIX)
#			include "LightLimitFix/LightLimitFix.hlsli"
#		endif

#		if defined(ISL) && defined(LIGHT_LIMIT_FIX)
#			include "InverseSquareLighting/InverseSquareLighting.hlsli"
#		endif

#		if defined(IBL)
#			include "IBL/IBL.hlsli"
#		endif

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	uint eyeIndex = Stereo::GetEyeIndexPS(input.HPosition, VPOSOffset);
	float2 screenPosition = FrameBuffer::DynamicResolutionParams1.xy * (FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy);

#		if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
	float3 viewDirection = normalize(input.WPosition.xyz);

	float viewDistance = length(input.WPosition.xyz);
	float distanceFactor = saturate(lerp(FrameBuffer::FrameParams.w, 1, (viewDistance - 8192) / (WaterParams.x - 8192)));
	float4 distanceMul = saturate(lerp(VarAmounts.z, 1, -(distanceFactor - 1))).xxxx;

	float distanceBlendFactor = distanceFactor;
#			if defined(UNIFIED_WATER)
	distanceBlendFactor = 1.0f;
#			endif

	bool isSpecular = false;

	float depth = 0;
	float primaryRawDepth = 0;
	float2 primaryDepthLogicalUV = 0.0.xx;

#			if defined(DEPTH)
#				if defined(VERTEX_ALPHA_DEPTH)
#					if defined(VC)
	distanceMul = saturate(input.TexCoord3.z);
#					endif
#				else
	distanceMul = 0;

	primaryRawDepth = GetRawScreenDepthWater(screenPosition);
	depth = ResolveScreenDepthWater(primaryRawDepth);
	primaryDepthLogicalUV =
		FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
#					if !defined(VR)
	float depthMul = length(float3((primaryDepthLogicalUV * 2 - 1) * depth / ProjData.xy, depth));
#					else
	float depthMul = CalculateDepthMultFromUV(Stereo::ConvertFromStereoUV(primaryDepthLogicalUV, eyeIndex, 1), depth, eyeIndex);
#					endif  //VR
	float3 depthAdjustedViewDirection = -viewDirection * depthMul;
	float viewSurfaceAngle = dot(depthAdjustedViewDirection, ReflectPlane[eyeIndex].xyz);

	float planeMul = (1 - ReflectPlane[eyeIndex].w / viewSurfaceAngle);
	float4 unclampedDistanceMul =
		planeMul * float4(length(depthAdjustedViewDirection).xx, abs(viewSurfaceAngle).xx) /
		FogParam.z;
	distanceMul = all(isfinite(unclampedDistanceMul)) ?
	                  saturate(unclampedDistanceMul) :
	                  0.0.xxxx;
#					if defined(HORIZON_FIX)
	if (FrameBuffer::ToStandardDepth(primaryRawDepth) >= HorizonFix::EmptyDepthThreshold)
		distanceMul = 1.0.xxxx;
#					endif
#				endif
#			endif

	float distanceFade = 0.0;
	float distantWaterFade = 0.0;
#			if defined(REFRACTIONS) && defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH) && !defined(UNDERWATER) && !defined(LOD) && !defined(INTERIOR)
	if (!(Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)) {
		float3 eyeToHeadOffset = 0.0.xxx;
#				if defined(VR)
		eyeToHeadOffset = FrameBuffer::CameraPosAdjust[eyeIndex].xyz -
		                  0.5 * (FrameBuffer::CameraPosAdjust[0].xyz + FrameBuffer::CameraPosAdjust[1].xyz);
#				endif
		float primaryColumnDepthUnits = planeMul * abs(viewSurfaceAngle);
		distanceFade = WaterDistanceFade::DistanceWeight(input.WPosition.xyz, eyeToHeadOffset);
		distantWaterFade = distanceFade * WaterDistanceFade::DepthWeight(primaryColumnDepthUnits);
	}
#			endif

#			if defined(UNDERWATER)
	float4 depthControl = float4(0, 1, 1, 0);
#			elif defined(LOD)
	float4 depthControl = float4(1, 0, 0, 1);
#			elif defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	float4 depthControl = float4(0, 0, 1, 0);
#			else
	// Surface normals and reflection distortion must stop revealing the seabed too.
	float4 depthControl = DepthControl * (lerp(distanceMul, 1.0.xxxx, distantWaterFade) - 1) + 1;
#			endif
	float3 viewPosition = mul(FrameBuffer::CameraView[eyeIndex], float4(input.WPosition.xyz, 1)).xyz;
	float2 screenUV = FrameBuffer::ViewToUV(viewPosition, true, eyeIndex);

	float waterParallaxDetailWeight = 1.0;
#			if defined(VR) && defined(WATER_PARALLAX)
	float waterParallaxFoveationMode = SharedData::VRFoveationModes.y;
	[branch] if (waterParallaxFoveationMode >= FOVEATED_SHADER_DETAIL_MODE_FEATHERED)
	{
		waterParallaxDetailWeight = GetVRWaterParallaxDetailWeight(saturate(screenUV), eyeIndex);
	}
#			endif

	WaterNormalData waterData = GetWaterNormal(input, distanceBlendFactor, depthControl.z, viewDirection, depth, eyeIndex, waterParallaxDetailWeight);
	float3 normal = waterData.normal;

	float fresnel = GetFresnelValue(normal, viewDirection);

#			if defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	float3 finalColor = 0.0.xxx;

	[unroll] for (int lightIndex = 0; lightIndex < NUM_SPECULAR_LIGHTS; ++lightIndex)
	{
		float3 lightVector = LightPos[lightIndex].xyz - (PosAdjust[eyeIndex].xyz + input.WPosition.xyz);
		float3 lightDirection = normalize(normalize(lightVector) - viewDirection);
		float lightFade = saturate(length(lightVector) / LightPos[lightIndex].w);
		float lightColorMul = (1 - lightFade * lightFade);
		float LdotN = saturate(dot(lightDirection, normal));
		uint lightFlags = Color::GetVanillaPointLightFlags(lightIndex);
		bool isPointLightLinear = (lightFlags & Color::PointLightFlagLinear) != 0;
		float3 lightColor = (Color::PointLightPreserveHDRIntensity(LightColor[lightIndex].xyz, isPointLightLinear, lightFlags) * Color::VanillaNormalization() * (FresnelRI.z > 0.0 ? pow(LdotN, FresnelRI.z) : 1.0)) * lightColorMul;
		finalColor += lightColor;
	}

	finalColor *= fresnel;
	finalColor = ApplyWaterAppearanceBrightness(finalColor);
#				if defined(CS_DEBUG_WETNESS)
	// DEBUG MODE: Override specular color with debug visualization
	float3 debugColor = CS_GET_DEBUG_WETNESS_COLOR_SPECULAR(waterData.rippleInfo, 2.5, 4.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#				endif

	isSpecular = true;
#			else

	float shadow = 1;

	float screenNoise = Random::InterleavedGradientNoise(Stereo::EyeStableNoiseCoord(input.HPosition.xy, SharedData::BufferDim.xy), SharedData::FrameCount);

	float3 specularColor = GetWaterSpecularColor(input, normal, viewDirection, distanceBlendFactor, depthControl.y, eyeIndex);
	// LOD Blending chooses the height-faded reflection source inside
	// GetWaterSpecularColor. Apply the independent global amount only after that
	// blend has completed, so neither setting changes the other's interpolation.
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
		specularColor *= SharedData::waterAppearanceSettings.GlobalReflectionAmount;
	DiffuseOutput diffuseOutput = GetWaterDiffuseColor(
		input,
		normal,
		viewDirection,
		distanceMul,
		depthControl.y,
		fresnel,
		eyeIndex,
		screenNoise,
		depth,
		distantWaterFade,
		distanceFade);

#				if defined(REFRACTIONS)
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		diffuseOutput.refractionMul = saturate(
			diffuseOutput.refractionMul *
			SharedData::waterAppearanceSettings.Muddiness);
	}
#				endif

#				if defined(UNIFIED_WATER) && defined(REFRACTIONS) && defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH) && !defined(UNDERWATER) && !defined(LOD)
	// This draw-uniform guard skips disabled work without splitting derivative quads.
	[branch] if (SharedData::unifiedWaterSettings.ShallowWaterStrength > 0.0)
	{
		// Refraction can cross banks as the view changes; it must not move surface coverage.
		float shallowColumnDepth = -1.0;
		if (DepthOrder::IsInteriorDepth(primaryRawDepth, 1e-5) && !FrameBuffer::IsNearerDepth(primaryRawDepth, input.HPosition.z)) {
			float2 primaryClipXY = Stereo::ConvertFromStereoUV(primaryDepthLogicalUV, eyeIndex) * float2(2, -2) + float2(-1, 1);
			float4 primaryPositionH = mul(FrameBuffer::CameraViewProjInverse[eyeIndex], float4(primaryClipXY, primaryRawDepth, 1));
			shallowColumnDepth = WaterShallowSurface::ColumnDepth(primaryPositionH, input.WPosition.xyz, ReflectPlane[eyeIndex].xyz);
		}
		// Derivatives must execute for the whole quad, including invalid scene depths.
		float columnFootprint = fwidth(shallowColumnDepth);
		float shallowWeight = WaterShallowSurface::Weight(
			shallowColumnDepth, columnFootprint,
			SharedData::unifiedWaterSettings.ShoreDepthBlendRangeUnits,
			SharedData::unifiedWaterSettings.ShoreContactMinFadePixels,
			SharedData::unifiedWaterSettings.ShallowSurfaceDepthRangeUnits);
		diffuseOutput.refractionMul = lerp(diffuseOutput.refractionMul, 1.0,
			0.5 * shallowWeight * SharedData::unifiedWaterSettings.ShallowWaterStrength);
	}
#				endif
	// Opacity and depth tint must converge together when distant terrain is incomplete.
	diffuseOutput.refractionMul = lerp(diffuseOutput.refractionMul, 1.0, distantWaterFade);

#				if defined(VOLUMETRIC_SHADOWS)
	float surfaceShadow = 1.0;
	if (ShadowSampling::HasDirectionalShadows()) {
		float dirShadow = ShadowSampling::Get3DFilteredShadow(input.WPosition.xyz, diffuseOutput.refractedViewDirection, input.HPosition.xy, eyeIndex, surfaceShadow);

		float3 dirColor;
		float3 ambientColor;
#					if defined(SKYLIGHTING) && !defined(INTERIOR)
		ShadowSampling::ExtractLighting(diffuseOutput.refractionDiffuseColor, dirColor, ambientColor, diffuseOutput.skylightingDiffuse);
#					else
		ShadowSampling::ExtractLighting(diffuseOutput.refractionDiffuseColor, dirColor, ambientColor);
#					endif

		dirColor *= dirShadow;

#					if defined(SKYLIGHTING)

#						if defined(IBL) && !defined(INTERIOR)
		if (!SharedData::iblSettings.EnableIBL)
#						endif
		{
			ambientColor = Color::ScaleIrradianceByLinear(ambientColor, diffuseOutput.skylightingDiffuse);
		}
#					endif

		diffuseOutput.refractionDiffuseColor = dirColor + ambientColor;
	}
#				else
	float surfaceShadow = 1.0;
#				endif

	float3 diffuseColor = lerp(diffuseOutput.refractionColor, diffuseOutput.refractionDiffuseColor, diffuseOutput.refractionMul);

	depthControl = DepthControl * (lerp(distanceMul, 1.0.xxxx, distantWaterFade) - 1) + 1;

	float3 specularLighting = 0;

#				if defined(LIGHT_LIMIT_FIX)
	uint lightCount = 0;
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld) != 0;
	const bool inReflection = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection) != 0;
	// Reuse LLF's bounded candidate cache. Reflection passes cannot raymarch the
	// main-view depth buffer, and the packed flags already honor point/particle
	// and interiors-only settings.
	const bool contactShadowsEnabled =
		SharedData::lightLimitFixSettings.ContactShadowFlags != 0 && inWorld && !inReflection;
	uint contactShadowOffset = 0;
	uint contactShadowCount = 0;
	float contactShadowNoise = 0.0;
	bool hasContactShadowNoise = false;
	float2 contactShadowScreenDim = 0.0;
	float contactShadowDetailWeight = 1.0;
#					if defined(VR)
	contactShadowDetailWeight = GetVRWaterFoveatedDetailWeight(
		SharedData::VRFoveationData0.w,
		saturate(screenUV),
		eyeIndex);
	const bool contactShadowDetailEnabled = FoveatedIsShaderDetailActive(contactShadowDetailWeight);
#					else
	const bool contactShadowDetailEnabled = true;
#					endif
	[branch] if (contactShadowsEnabled && contactShadowDetailEnabled)
		contactShadowScreenDim = LightLimitFix::GetContactShadowScreenDim();

	uint clusterIndex = 0;
	if (LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex)) {
		lightCount = LightLimitFix::lightGrid[clusterIndex].lightCount;
		uint lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
		[branch] if (contactShadowsEnabled && contactShadowDetailEnabled)
			LightLimitFix::GetContactShadowClusterRange(clusterIndex, contactShadowOffset, contactShadowCount);
		[loop] for (uint i = 0; i < lightCount; i++)
		{
			uint clusteredLightIndex = LightLimitFix::lightList[lightOffset + i];
			LightLimitFix::Light light = LightLimitFix::lights[clusteredLightIndex];
			const bool usesEngineWaterPath =
				(light.lightFlags & (LightLimitFix::LightFlags::PortalStrict | LightLimitFix::LightFlags::Shadow)) != 0;
			const bool affectsWater = (light.lightFlags & LightLimitFix::LightFlags::AffectWater) != 0;
			if (LightLimitFix::IsLightIgnored(light) || usesEngineWaterPath || !affectsWater) {
				continue;
			}

			float3 lightDirection = light.positionWS[eyeIndex].xyz - input.WPosition.xyz;
			float lightDist = length(lightDirection);

#					if defined(ISL)
			float intensityMultiplier = InverseSquareLighting::GetAttenuation(lightDist, light);
#					else
			float intensityFactor = saturate(lightDist / light.radius);
			float intensityMultiplier = 1 - intensityFactor * intensityFactor;
#					endif

			if (intensityMultiplier == 0.0)
				continue;

			float3 normalizedLightDirection = normalize(lightDirection);

			float3 H = normalize(normalizedLightDirection - viewDirection);
			float HdotN = saturate(dot(H, normal));

			const bool isPointLightLinear = light.lightFlags & LightLimitFix::LightFlags::Linear;
			float3 lightColor = Color::PointLightPreserveHDRIntensity(light.color.xyz, isPointLightLinear, light.lightFlags) * Color::VanillaNormalization() * (FresnelRI.z > 0.0 ? pow(HdotN, FresnelRI.z) : 1.0) * light.fade * intensityMultiplier;

			float contactShadow = 1.0;
			const bool isParticleLight = (light.lightFlags & LightLimitFix::LightFlags::Particle) != 0;
			[branch] if (
				contactShadowsEnabled &&
				contactShadowDetailEnabled &&
				contactShadowCount > 0 &&
				intensityMultiplier > 1e-5 &&
				LightLimitFix::CanUseContactShadows(light, isParticleLight))
			{
				// Tiny lobes stay lit without tracing; signed colors need the same magnitude bound.
				const float3 lightMagnitude = abs(lightColor);
				[branch] if (max(lightMagnitude.x, max(lightMagnitude.y, lightMagnitude.z)) > 1e-4)
				{
					[branch] if (LightLimitFix::IsContactShadowCandidate(clusteredLightIndex, contactShadowOffset, contactShadowCount))
					{
						if (!hasContactShadowNoise) {
							contactShadowNoise = Random::InterleavedGradientNoise(
								LightLimitFix::GetContactShadowNoiseCoord(input.HPosition.xy, screenUV, contactShadowScreenDim),
								SharedData::FrameCount);
							hasContactShadowNoise = true;
						}

						contactShadow = LightLimitFix::ContactShadows(
							viewPosition,
							screenUV,
							light.positionWS[eyeIndex].xyz,
							contactShadowNoise,
							contactShadowScreenDim,
							isParticleLight,
							eyeIndex);
#					if defined(VR)
						contactShadow = lerp(1.0, contactShadow, contactShadowDetailWeight);
#					endif
					}
				}
			}

			specularLighting += lightColor * contactShadow;
		}
	}
	specularColor += specularLighting * 3;
#				endif

#				if defined(UNDERWATER)
	float3 finalSpecularColor = lerp(Color::Water(ShallowColor.xyz), specularColor, 0.5);
	float3 finalColor = saturate(1 - length(input.WPosition.xyz) * 0.002) * ((1 - fresnel) * (diffuseColor - finalSpecularColor)) + finalSpecularColor;
	finalColor = ApplyWaterAppearanceBrightness(finalColor);
	// Add ripple and splash color effects for underwater
#					if defined(CS_DEBUG_WETNESS)
	// DEBUG MODE: Override water color with debug visualization (darker for underwater)
	float3 debugColor = CS_GET_DEBUG_WETNESS_COLOR_UNDERWATER(waterData.rippleInfo, 1.5, 2.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#					endif
#				else
	float3 sunColor = GetSunColor(normal, viewDirection) * surfaceShadow;

#					if !defined(VOLUMETRIC_SHADOWS)
	if (!(Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior) && any(sunColor > 0.0)) {
		sunColor *= ShadowSampling::GetWaterShadow(screenNoise, input.WPosition.xyz, eyeIndex);
	}
#					endif

#					if defined(VC)
	float specularFraction = lerp(1, fresnel * diffuseOutput.refractionMul, distanceBlendFactor);
	float3 finalColorPreFog = lerp(diffuseColor, specularColor, specularFraction) + sunColor * depthControl.w;

#						if !defined(UNIFIED_WATER)
	float fogDistanceFactor = input.FogParam.w;
	float3 fogColor = Color::Fog(input.FogParam.xyz);
#						else
	float fogDistanceFactor = min(FogFarColor.w, pow(saturate(length(input.WPosition.xyz) * FogParam.y - FogParam.x), FresnelRI.y));
	float3 fogColor = Color::Fog(lerp(FogNearColor.xyz, FogFarColor.xyz, fogDistanceFactor));
#						endif

#						if defined(IBL)
	if (SharedData::iblSettings.EnableIBL) {
		fogColor = ImageBasedLighting::GetFogIBLColor(fogColor);
	}
#						endif
	fogColor = AdaptiveBalanceAppearance::ApplyFog(fogColor);

	float3 finalColor = lerp(finalColorPreFog, fogColor * PosAdjust[eyeIndex].w, Color::FogAlpha(fogDistanceFactor));

	finalColor = ApplyWaterAppearanceBrightness(finalColor);

#						if defined(CS_DEBUG_WETNESS)
	// DEBUG MODE: Override water color with debug visualization
	float3 debugColor = CS_GET_DEBUG_WETNESS_COLOR_STANDARD(waterData.rippleInfo, 2.0, 3.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#						endif

#					else
	float specularFraction = lerp(1, fresnel, distanceBlendFactor);
	float3 finalColorPreFog = lerp(diffuseOutput.refractionDiffuseColor, specularColor, specularFraction) + sunColor * depthControl.w;

#						if !defined(UNIFIED_WATER)
	float fogDistanceFactor = input.FogParam.w;
	float3 preFogColor = Color::Fog(input.FogParam.xyz);
#						else
	float fogDistanceFactor = min(FogFarColor.w, pow(saturate(length(input.WPosition.xyz) * FogParam.y - FogParam.x), FresnelRI.y));
	float3 preFogColor = Color::Fog(lerp(FogNearColor.xyz, FogFarColor.xyz, fogDistanceFactor));
#						endif

#						if defined(IBL)
	if (SharedData::iblSettings.EnableIBL) {
		preFogColor = ImageBasedLighting::GetFogIBLColor(preFogColor);
	}
#						endif
	preFogColor = AdaptiveBalanceAppearance::ApplyFog(preFogColor);

	finalColorPreFog = lerp(finalColorPreFog, preFogColor * PosAdjust[eyeIndex].w, Color::FogAlpha(fogDistanceFactor));

	float3 refractionColor = diffuseOutput.refractionColor;

	float fogFactor = min(FogParam.w, pow(saturate(-diffuseOutput.depth * FogParam.y - FogParam.x), FogParam.z));
	float3 fogColor = Color::Fog(lerp(FogNearColor.xyz, FogFarColor.xyz, fogFactor));
#						if defined(IBL)
	if (SharedData::iblSettings.EnableIBL) {
		fogColor = ImageBasedLighting::GetFogIBLColor(fogColor);
	}
#						endif
	fogColor = AdaptiveBalanceAppearance::ApplyFog(fogColor);
	refractionColor = lerp(refractionColor, fogColor, Color::FogAlpha(fogFactor));

	float3 finalColor = lerp(refractionColor, finalColorPreFog, diffuseOutput.refractionMul);
	finalColor = ApplyWaterAppearanceBrightness(finalColor);
#						if defined(CS_DEBUG_WETNESS)
	// DEBUG MODE: Override water color with debug visualization
	float3 debugColor = CS_GET_DEBUG_WETNESS_COLOR_STANDARD(waterData.rippleInfo, 2.0, 3.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#						endif
#					endif

#				endif
#			endif
#			if defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	// Bound the additive local-light pass without clamping the primary HDR water output.
	psout.Lighting = float4(saturate(finalColor), isSpecular);
#			else
	psout.Lighting = float4(finalColor, isSpecular);
#			endif
#		endif

#		if defined(STENCIL)
	float3 viewDirection = normalize(input.WorldPosition.xyz);
	float3 normal =
		normalize(cross(ddx_coarse(input.WorldPosition.xyz), ddy_coarse(input.WorldPosition.xyz)));
	float VdotN = dot(viewDirection, normal);
	psout.WaterMask = float4(0, 0, VdotN, 0);

	psout.MotionVector = MotionBlur::GetSSMotionVector(input.WorldPosition, input.PreviousWorldPosition);
#		endif

	return psout;
}

#	endif

#endif
