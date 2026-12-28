#if defined(SKINNED) || defined(SKIN) || defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE) || defined(HAIR)
#	undef SNOW_COVER
#endif

#include "Common/ReverseZ.hlsli"
#define LIGHTING
#define LL_COLOR_ADJUSTMENTS_USE_EXTRA_FLAGS

#include "Common/CharacterCategoryMask.hlsli"
#include "Common/Color.hlsli"
#include "Common/EyeAppearance.hlsli"
#include "Common/Finite.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/LodLandscape.hlsli"
#include "Common/Math.hlsli"
#include "Common/MotionBlur.hlsli"
#include "Common/Permutation.hlsli"
#include "Common/ProjectedMaterial.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Skinned.hlsli"
#include "Common/SpecularAntialiasing.hlsli"
#include "Common/Triplanar.hlsli"

#if defined(FUR_SHELLS)
#	include "FurShells/FurShells.hlsli"
#endif

#if defined(DETAIL_MAPS)
#	include "DetailMaps/DetailMaps.hlsli"
#endif

#if defined(FACEGEN) || defined(FACEGEN_RGB_TINT)
#	define SKIN
#endif

#if !defined(DYNAMIC_CUBEMAPS) && defined(IBL)
#	undef IBL
#endif

#if (defined(TREE_ANIM) || defined(LANDSCAPE)) && !defined(VC)
#	define VC
#endif  // TREE_ANIM || LANDSCAPE || !VC

#if defined(LODOBJECTS) || defined(LODOBJECTSHD) || defined(LODLANDNOISE) || defined(WORLD_MAP)
#	define LOD
#endif

#if defined(SNOW_COVER) && defined(PSHADER)
#	if defined(TRUE_PBR) && !defined(GLINT)
#		define SNOW_COVER_GLINT
#		define GLINT
#	endif
#endif

#if defined(VSHADER)
struct VS_INPUT
{
	float4 Position: POSITION0;
	float2 TexCoord0: TEXCOORD0;
#	if !defined(MODELSPACENORMALS)
	float4 Normal: NORMAL0;
	float4 Bitangent: BINORMAL0;
#	endif  // !MODELSPACENORMALS

#	if defined(VC)
	float4 Color: COLOR0;
#		if defined(LANDSCAPE)
	float4 LandBlendWeights1: TEXCOORD2;
	float4 LandBlendWeights2: TEXCOORD3;
#		endif  // LANDSCAPE
#	endif      // VC
#	if defined(SKINNED)
	float4 BoneWeights: BLENDWEIGHT0;
	float4 BoneIndices: BLENDINDICES0;
#	endif  // SKINNED
#	if defined(EYE)
	float EyeParameter: TEXCOORD2;
#	endif  // EYE
#	if defined(VR) || defined(FUR_SHELLS)
	uint InstanceID: SV_INSTANCEID;
#	endif  // VR || FUR_SHELLS
};
#endif

struct VS_OUTPUT
{
	float4 Position: SV_POSITION0;
#if defined(TERRAIN_DECAL_CLIP)
	float3 TerrainDecalClip: SV_ClipDistance1;
#endif
#if (defined(PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
	float4
#else
	float2
#endif  // (defined (PROJECTED_UV) && !defined(SKINNED)) || defined(LANDSCAPE)
		TexCoord0: TEXCOORD0;

#if defined(WORLD_MAP)
	float3 InputPosition: TEXCOORD4;
#endif

#if defined(SKINNED) || !defined(MODELSPACENORMALS)
	float3 TBN0: TEXCOORD1;
	float3 TBN1: TEXCOORD2;
	float3 TBN2: TEXCOORD3;
#endif  // defined(SKINNED) || !defined(MODELSPACENORMALS)
#if defined(EYE)
	float3 EyeNormal: TEXCOORD6;
#elif defined(LANDSCAPE)
	float4 LandBlendWeights1: TEXCOORD6;
	float4 LandBlendWeights2: TEXCOORD7;
#	if defined(TERRAIN_TESSELLATION)
	float4 TerrainMaterial: TEXCOORD13;
#	endif
#elif defined(PROJECTED_UV) && !defined(SKINNED)
	float3 TexProj: TEXCOORD7;
#endif  // EYE

	float4 WorldPosition: POSITION1;
	float4 PreviousWorldPosition: POSITION2;
	float4 Color: COLOR0;
	float4 FogParam: COLOR1;

#if defined(VR)
	float ClipDistance: SV_ClipDistance0;  // o11
	float CullDistance: SV_CullDistance0;  // p11
#endif

	float3 ModelPosition: TEXCOORD12;
#if defined(FUR_SHELLS)
	nointerpolation float FurShell: TEXCOORD13;
	float4 FurRoot: TEXCOORD14;
	float3 FurTouch: TEXCOORD15;
#endif
};
#ifdef VSHADER

cbuffer PerTechnique : register(b0)
{
#	if !defined(VR)
	float4 HighDetailRange[1] : packoffset(c0);  // loaded cells center in xy, size in zw
	float4 FogParam : packoffset(c1);
	float4 FogNearColor : packoffset(c2);
	float4 FogFarColor : packoffset(c3);
#	else
	float4 HighDetailRange[2] : packoffset(c0);  // loaded cells center in xy, size in zw
	float4 FogParam : packoffset(c2);
	float4 FogNearColor : packoffset(c3);
	float4 FogFarColor : packoffset(c4);
#	endif  // VR
};

cbuffer PerMaterial : register(b1)
{
	float4 LeftEyeCenter : packoffset(c0);
	float4 RightEyeCenter : packoffset(c1);
	float4 TexcoordOffset : packoffset(c2);
};

cbuffer PerGeometry : register(b2)
{
#	if !defined(VR)
	row_major float3x4 World[1] : packoffset(c0);
	row_major float3x4 PreviousWorld[1] : packoffset(c3);
	float4 EyePosition[1] : packoffset(c6);
	float4 LandBlendParams : packoffset(c7);  // offset in xy, gridPosition in yw
	float4 TreeParams : packoffset(c8);       // wind magnitude in y, amplitude in z, leaf frequency in w
	float2 WindTimers : packoffset(c9);
	row_major float3x4 TextureProj[1] : packoffset(c10);
	float IndexScale : packoffset(c13);
	float4 WorldMapOverlayParameters : packoffset(c14);
#	else   // VR has 49 vs 30 entries
	row_major float3x4 World[2] : packoffset(c0);
	row_major float3x4 PreviousWorld[2] : packoffset(c6);
	float4 EyePosition[2] : packoffset(c12);
	float4 LandBlendParams : packoffset(c14);  // offset in xy, gridPosition in yw
	float4 TreeParams : packoffset(c15);       // wind magnitude in y, amplitude in z, leaf frequency in w
	float2 WindTimers : packoffset(c16);
	row_major float3x4 TextureProj[2] : packoffset(c17);
	float IndexScale : packoffset(c23);
	float4 WorldMapOverlayParameters : packoffset(c24);
#	endif  // VR
};

cbuffer VS_PerFrame : register(b12)
{
#	if !defined(VR)
	row_major float3x3 ScreenProj[1] : packoffset(c0);
	row_major float4x4 Proj[1] : packoffset(c4);
	row_major float4x4 ViewProj[1] : packoffset(c8);
#		if defined(SKINNED)
	float3 BonesPivot[1] : packoffset(c40);
	float3 PreviousBonesPivot[1] : packoffset(c41);
#		endif  // SKINNED
#	else
	row_major float3x3 ScreenProj[2] : packoffset(c0);
	row_major float4x4 Proj[2] : packoffset(c8);
	row_major float4x4 ViewProj[2] : packoffset(c16);
#		if defined(SKINNED)
	float3 BonesPivot[2] : packoffset(c80);
	float3 PreviousBonesPivot[2] : packoffset(c82);
#		endif  // SKINNED
#	endif      // VR
};

#	if defined(TREE_ANIM)
float2 GetTreeShiftVector(float4 position, float4 color)
{
	precise float4 tmp1 = (TreeParams.w * TreeParams.y).xxxx * WindTimers.xxyy;
	precise float4 tmp2 = float4(0.1, 0.25, 0.1, 0.25) * tmp1 + dot(position.xyz, 1.0.xxx).xxxx;
	precise float4 tmp3 = abs(-1.0.xxxx + 2.0.xxxx * frac(0.5.xxxx + tmp2.xyzw));
	precise float4 tmp4 = (tmp3 * tmp3) * (3.0.xxxx - 2.0.xxxx * tmp3);
	return (tmp4.xz + 0.1.xx * tmp4.yw) * (TreeParams.z * color.w).xx;
}
#	endif  // TREE_ANIM

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT vsout;

	precise float4 inputPosition = float4(input.Position.xyz, 1.0);

	uint eyeIndex = Stereo::GetEyeIndexVS(
#	if defined(VR)
		input.InstanceID
#	endif
	);
#	if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	inputPosition = LodLandscape::AdjustLodLandscapeVertexPositionMS(inputPosition, float4x4(World[eyeIndex], float4(0, 0, 0, 1)), HighDetailRange[eyeIndex]);
#	endif  // defined(LODLANDNOISE) || defined(LODLANDSCAPE)

	precise float4 previousInputPosition = inputPosition;

#	if defined(FUR_SHELLS)
	const uint furShellIndex = FurShells::GetShellIndex(input.InstanceID);
	const float furShell = FurShells::GetShell(furShellIndex, FurShells::ShellCount);
	const float previousFurShell = furShell > 0.0 ? FurShells::GetShell(furShellIndex, FurShells::PreviousShape.y) : 0.0;
	const float4 furRootPosition = inputPosition;
#		if defined(MODELSPACENORMALS)
	const float3 furNormal = FurShells::GetModelNormal(input.TexCoord0.xy * TexcoordOffset.zw + TexcoordOffset.xy);
#		else
	const float3 furNormal = input.Normal.xyz * 2.0 - 1.0;
#		endif
	inputPosition.xyz += furNormal * (FurShells::Length * FurShells::GetWetLength(FurShells::Current.WetStrength) * furShell);
	previousInputPosition.xyz += furNormal * (FurShells::PreviousShape.x * FurShells::GetWetLength(FurShells::Previous.WetStrength) * previousFurShell);
#	endif

#	if defined(TREE_ANIM)
	precise float2 treeShiftVector = GetTreeShiftVector(input.Position, input.Color);
	float3 normal = -1.0.xxx + 2.0.xxx * input.Normal.xyz;

	inputPosition.xyz += normal.xyz * treeShiftVector.x;
	previousInputPosition.xyz += normal.xyz * treeShiftVector.y;
#	endif

#	if defined(SKINNED)
	precise int4 actualIndices = 765.01.xxxx * input.BoneIndices.xyzw;

	float3x4 previousWorldMatrix =
		Skinned::GetBoneTransformMatrix(PreviousBones, actualIndices, PreviousBonesPivot[eyeIndex], input.BoneWeights);
	precise float4 previousWorldPosition =
		float4(mul(previousInputPosition, transpose(previousWorldMatrix)), 1);

	float3x4 worldMatrix = Skinned::GetBoneTransformMatrix(Bones, actualIndices, BonesPivot[eyeIndex], input.BoneWeights);
	precise float4 worldPosition = float4(mul(inputPosition, transpose(worldMatrix)), 1);

	float4 viewPos = mul(ViewProj[eyeIndex], worldPosition);
#	else   // !SKINNED
	precise float4 previousWorldPosition = float4(mul(PreviousWorld[eyeIndex], previousInputPosition), 1);
	precise float4 worldPosition = float4(mul(World[eyeIndex], inputPosition), 1);
	precise float4x4 world4x4 = float4x4(World[eyeIndex][0], World[eyeIndex][1], World[eyeIndex][2], float4(0, 0, 0, 1));
	precise float4x4 modelView = mul(ViewProj[eyeIndex], world4x4);
	float4 viewPos = mul(modelView, inputPosition);
#	endif  // SKINNED

#	if defined(FUR_SHELLS)
#		if defined(SKINNED)
	const float3 furWorldVector = mul((float3x3)worldMatrix, furNormal);
	const float3 previousFurWorldVector = mul((float3x3)previousWorldMatrix, furNormal);
#		else
	const float3 furWorldVector = mul((float3x3)World[eyeIndex], furNormal);
	const float3 previousFurWorldVector = mul((float3x3)PreviousWorld[eyeIndex], furNormal);
#		endif
	float3 furTouchDebug, previousFurTouchDebug;
	worldPosition.xyz += FurShells::GetDisplacement(false, worldPosition.xyz, furWorldVector, furShell, eyeIndex, furTouchDebug);
	previousWorldPosition.xyz += FurShells::GetDisplacement(true, previousWorldPosition.xyz, previousFurWorldVector, previousFurShell, eyeIndex, previousFurTouchDebug);
	viewPos = mul(ViewProj[eyeIndex], worldPosition);
#		if defined(SKINNED)
	const float4 furRootViewPos = mul(ViewProj[eyeIndex], float4(mul(furRootPosition, transpose(worldMatrix)), 1));
#		else
	const float4 furRootViewPos = mul(ViewProj[eyeIndex], float4(mul(World[eyeIndex], furRootPosition), 1));
#		endif
#	endif

	vsout.Position = viewPos;

#	if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float lodDepthBias = min(1, 1e-4 * max(0, FrameBuffer::ToStandardClipZ(viewPos, FrameBuffer::IsReverseProjection(Proj[eyeIndex])) - 70000)) * 0.5;
	vsout.Position = FrameBuffer::OffsetClipDepth(vsout.Position, lodDepthBias, FrameBuffer::IsReverseProjection(Proj[eyeIndex]));
#	endif

	float2 uv = input.TexCoord0.xy * TexcoordOffset.zw + TexcoordOffset.xy;
#	if defined(LANDSCAPE)
	vsout.TexCoord0.zw = (uv * 0.010416667.xx + LandBlendParams.xy) * float2(1, -1) + float2(0, 1);
#	elif defined(PROJECTED_UV) && !defined(SKINNED)
	vsout.TexCoord0.z = mul(TextureProj[eyeIndex][0], inputPosition);
	vsout.TexCoord0.w = mul(TextureProj[eyeIndex][1], inputPosition);
#	endif
	vsout.TexCoord0.xy = uv;

#	if defined(WORLD_MAP)
	vsout.InputPosition.xyz = WorldMapOverlayParameters.xyz + worldPosition.xyz;
#	endif

#	if defined(SKINNED)
	float3x3 boneRSMatrix = Skinned::GetBoneRSMatrix(Bones, actualIndices, input.BoneWeights);
#	endif

#	if !defined(MODELSPACENORMALS)
	float3x3 tbn = float3x3(
		float3(input.Position.w, input.Normal.w * 2 - 1, input.Bitangent.w * 2 - 1),
		input.Bitangent.xyz * 2.0.xxx + -1.0.xxx,
		input.Normal.xyz * 2.0.xxx + -1.0.xxx);
	float3x3 tbnTr = transpose(tbn);

#		if defined(SKINNED)
	float3x3 worldTbnTr = transpose(mul(transpose(tbnTr), transpose(boneRSMatrix)));
	float3x3 worldTbnTrTr = transpose(worldTbnTr);
	worldTbnTrTr[0] = normalize(worldTbnTrTr[0]);
	worldTbnTrTr[1] = normalize(worldTbnTrTr[1]);
	worldTbnTrTr[2] = normalize(worldTbnTrTr[2]);
	worldTbnTr = transpose(worldTbnTrTr);
	vsout.TBN0.xyz = worldTbnTr[0];
	vsout.TBN1.xyz = worldTbnTr[1];
	vsout.TBN2.xyz = worldTbnTr[2];
#		else
	vsout.TBN0.xyz = mul(tbn, World[eyeIndex][0].xyz);
	vsout.TBN1.xyz = mul(tbn, World[eyeIndex][1].xyz);
	vsout.TBN2.xyz = mul(tbn, World[eyeIndex][2].xyz);
	float3x3 tempTbnTr = transpose(float3x3(vsout.TBN0.xyz, vsout.TBN1.xyz, vsout.TBN2.xyz));
	tempTbnTr[0] = normalize(tempTbnTr[0]);
	tempTbnTr[1] = normalize(tempTbnTr[1]);
	tempTbnTr[2] = normalize(tempTbnTr[2]);
	tempTbnTr = transpose(tempTbnTr);
	vsout.TBN0.xyz = tempTbnTr[0];
	vsout.TBN1.xyz = tempTbnTr[1];
	vsout.TBN2.xyz = tempTbnTr[2];
#		endif
#	elif defined(SKINNED)
	float3x3 boneRSMatrixTr = transpose(boneRSMatrix);
	float3x3 worldTbnTr = transpose(float3x3(normalize(boneRSMatrixTr[0]),
		normalize(boneRSMatrixTr[1]), normalize(boneRSMatrixTr[2])));

	vsout.TBN0.xyz = worldTbnTr[0];
	vsout.TBN1.xyz = worldTbnTr[1];
	vsout.TBN2.xyz = worldTbnTr[2];
#	endif

#	if defined(LANDSCAPE)
	vsout.LandBlendWeights1 = input.LandBlendWeights1;
#		if defined(TERRAIN_TESSELLATION)
	vsout.TerrainMaterial = 0;
#		endif

	float2 gridOffset = LandBlendParams.zw - input.Position.xy;
	vsout.LandBlendWeights2.w = 1 - saturate(0.000375600968 * (9625.59961 - length(gridOffset)));
	vsout.LandBlendWeights2.xyz = input.LandBlendWeights2.xyz;
#	elif defined(PROJECTED_UV) && !defined(SKINNED)
	float3x3 texProjWorld3x3 = float3x3(World[eyeIndex][0].xyz, World[eyeIndex][1].xyz, World[eyeIndex][2].xyz);
	vsout.TexProj = mul(texProjWorld3x3, TextureProj[eyeIndex][2].xyz);
#	endif

#	if defined(EYE)
	precise float4 modelEyeCenter = float4(LeftEyeCenter.xyz + input.EyeParameter.xxx * (RightEyeCenter.xyz - LeftEyeCenter.xyz), 1);
	vsout.EyeNormal.xyz = normalize(worldPosition.xyz - mul(modelEyeCenter, transpose(worldMatrix)));
#	endif  // EYE

	vsout.WorldPosition = worldPosition;
	vsout.PreviousWorldPosition = previousWorldPosition;

#	if defined(VC)
	vsout.Color = input.Color;
#	else
	vsout.Color = 1.0.xxxx;
#	endif  // VC

	float fogColorParam = min(FogParam.w,
		exp2(FogParam.z * log2(saturate(length(FrameBuffer::ToStandardClip(viewPos, FrameBuffer::IsReverseProjection(Proj[eyeIndex]))) * FogParam.y - FogParam.x))));

	vsout.FogParam.xyz = lerp(FogNearColor.xyz, FogFarColor.xyz, fogColorParam);
	vsout.FogParam.w = fogColorParam;

#	if defined(VR)
	Stereo::VR_OUTPUT VRout = Stereo::GetVRVSOutput(vsout.Position, eyeIndex);
	vsout.Position = VRout.VRPosition;
	vsout.ClipDistance.x = VRout.ClipDistance;
	vsout.CullDistance.x = VRout.CullDistance;
#	endif  // VR

	vsout.ModelPosition = input.Position.xyz;

#	if defined(FUR_SHELLS)
	vsout.FurShell = furShell;
	vsout.FurRoot = furRootViewPos;
	vsout.FurTouch = furTouchDebug;
#	endif

	return vsout;
}
#endif  // VSHADER

typedef VS_OUTPUT PS_INPUT;

#if defined(TERRAIN_BLENDING)
#	define TERRAIN_BLENDING_OBJECTS
#endif

#if !defined(LANDSCAPE)
#	undef TERRAIN_BLENDING
#endif

#if defined(DEFERRED)
struct PS_OUTPUT
{
	float4 Diffuse: SV_Target0;
	float4 MotionVectors: SV_Target1;
	float4 NormalGlossiness: SV_Target2;
	float4 Albedo: SV_Target3;
	float4 Specular: SV_Target4;
	float4 Reflectance: SV_Target5;
	float4 Masks: SV_Target6;
	float4 Masks2: SV_Target7;
};
#else
struct PS_OUTPUT
{
	float4 Diffuse: SV_Target0;
	float4 MotionVectors: SV_Target1;
};
#endif

#ifdef PSHADER

#	if defined(DEFERRED)
/** Keep terrain reflection parameters paired with the selected surface normal. */
void ApplyDeferredMaterialCoverage(float coverage, float screenNoise, bool additiveLighting,
	out float normalCoverage, inout float reflectionCoverage)
{
	// Additive layers preserve the underlying normals and gloss.
	float stochasticBlend = !additiveLighting && (screenNoise * screenNoise) < coverage ? 1.0 : 0.0;
	normalCoverage = stochasticBlend;
#		if defined(TERRAIN_BLENDING)
	reflectionCoverage = stochasticBlend;
#		endif
}
#	endif

SamplerState SampTerrainParallaxSampler : register(s1);

#	if defined(LANDSCAPE)

SamplerState SampColorSampler : register(s0);

#		define SampLandColor2Sampler SampColorSampler
#		define SampLandColor3Sampler SampColorSampler
#		define SampLandColor4Sampler SampColorSampler
#		define SampLandColor5Sampler SampColorSampler
#		define SampLandColor6Sampler SampColorSampler
#		define SampNormalSampler SampColorSampler
#		define SampLandNormal2Sampler SampColorSampler
#		define SampLandNormal3Sampler SampColorSampler
#		define SampLandNormal4Sampler SampColorSampler
#		define SampLandNormal5Sampler SampColorSampler
#		define SampLandNormal6Sampler SampColorSampler
#		define SampRMAOSSampler SampColorSampler
#		define SampLandRMAOS2Sampler SampColorSampler
#		define SampLandRMAOS3Sampler SampColorSampler
#		define SampLandRMAOS4Sampler SampColorSampler
#		define SampLandRMAOS5Sampler SampColorSampler
#		define SampLandRMAOS6Sampler SampColorSampler

#	else

SamplerState SampColorSampler : register(s0);

#		define SampNormalSampler SampColorSampler

#		if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
SamplerState SampSpecularSampler : register(s2);
#		endif
#		if defined(FACEGEN)
SamplerState SampTintSampler : register(s3);
SamplerState SampDetailSampler : register(s4);
#		elif defined(PARALLAX)
SamplerState SampParallaxSampler : register(s3);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
SamplerState SampProjDiffuseSampler : register(s3);
#		endif

#		if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
SamplerState SampEnvSampler : register(s4);
SamplerState SampEnvMaskSampler : register(s5);
#		endif

#		if defined(TRUE_PBR) && !defined(FACEGEN)
SamplerState SampParallaxSampler : register(s4);
#		endif
#		if defined(TRUE_PBR)
SamplerState SampRMAOSSampler : register(s5);
#		endif

SamplerState SampGlowSampler : register(s6);

#		if defined(MULTI_LAYER_PARALLAX)
SamplerState SampLayerSampler : register(s8);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
SamplerState SampProjNormalSampler : register(s8);
#		endif

SamplerState SampBackLightSampler : register(s9);

#		if defined(PROJECTED_UV)
SamplerState SampProjDetailSampler : register(s10);
#		endif

SamplerState SampCharacterLightProjNoiseSampler : register(s11);
SamplerState SampRimSoftLightWorldMapOverlaySampler : register(s12);

#		if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
SamplerState SampWorldMapOverlaySnowSampler : register(s13);
#		endif

#	endif

#	if defined(LOD_LAND_BLEND)
SamplerState SampLandLodBlend1Sampler : register(s13);
SamplerState SampLandLodBlend2Sampler : register(s15);
#	elif defined(LODLANDNOISE)
SamplerState SampLandLodNoiseSampler : register(s15);
#	endif

SamplerState SampShadowMaskSampler : register(s14);

#	if defined(LANDSCAPE)

Texture2D<float4> TexColorSampler : register(t0);
Texture2D<float4> TexLandColor2Sampler : register(t1);
Texture2D<float4> TexLandColor3Sampler : register(t2);
Texture2D<float4> TexLandColor4Sampler : register(t3);
Texture2D<float4> TexLandColor5Sampler : register(t4);
Texture2D<float4> TexLandColor6Sampler : register(t5);
Texture2D<float4> TexNormalSampler : register(t7);
Texture2D<float4> TexLandNormal2Sampler : register(t8);
Texture2D<float4> TexLandNormal3Sampler : register(t9);
Texture2D<float4> TexLandNormal4Sampler : register(t10);
Texture2D<float4> TexLandNormal5Sampler : register(t11);
Texture2D<float4> TexLandNormal6Sampler : register(t12);

Texture2D<float4> TexLandTHDisp0Sampler : register(t92);
Texture2D<float4> TexLandTHDisp1Sampler : register(t93);
Texture2D<float4> TexLandTHDisp2Sampler : register(t94);
Texture2D<float4> TexLandTHDisp3Sampler : register(t95);
Texture2D<float4> TexLandTHDisp4Sampler : register(t96);
Texture2D<float4> TexLandTHDisp5Sampler : register(t97);

#		if defined(TRUE_PBR)

Texture2D<float4> TexLandDisplacement0Sampler : register(t80);
Texture2D<float4> TexLandDisplacement1Sampler : register(t81);
Texture2D<float4> TexLandDisplacement2Sampler : register(t82);
Texture2D<float4> TexLandDisplacement3Sampler : register(t83);
Texture2D<float4> TexLandDisplacement4Sampler : register(t84);
Texture2D<float4> TexLandDisplacement5Sampler : register(t85);

Texture2D<float4> TexRMAOSSampler : register(t86);
Texture2D<float4> TexLandRMAOS2Sampler : register(t87);
Texture2D<float4> TexLandRMAOS3Sampler : register(t88);
Texture2D<float4> TexLandRMAOS4Sampler : register(t89);
Texture2D<float4> TexLandRMAOS5Sampler : register(t90);
Texture2D<float4> TexLandRMAOS6Sampler : register(t91);

#		endif

#	else

Texture2D<float4> TexColorSampler : register(t0);
Texture2D<float4> TexNormalSampler : register(t1);  // normal in xyz, glossiness in w if not modelspacenormal

#		if defined(MODELSPACENORMALS) && !defined(LODLANDNOISE)
Texture2D<float4> TexSpecularSampler : register(t2);
#		endif
#		if defined(FACEGEN)
Texture2D<float4> TexTintSampler : register(t3);
Texture2D<float4> TexDetailSampler : register(t4);
#		elif defined(PARALLAX)
Texture2D<float4> TexParallaxSampler : register(t3);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
Texture2D<float4> TexProjDiffuseSampler : register(t3);
#		endif

#		if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(SNOW_FLAG) || defined(EYE)) && !defined(FACEGEN)
TextureCube<float4> TexEnvSampler : register(t4);
Texture2D<float4> TexEnvMaskSampler : register(t5);
#		endif

#		if defined(TRUE_PBR) && !defined(FACEGEN)
Texture2D<float4> TexParallaxSampler : register(t4);
#		endif
#		if defined(TRUE_PBR)
Texture2D<float4> TexRMAOSSampler : register(t5);
#		endif

Texture2D<float4> TexGlowSampler : register(t6);

#		if defined(MULTI_LAYER_PARALLAX)
Texture2D<float4> TexLayerSampler : register(t8);
#		elif defined(PROJECTED_UV) && !defined(SPARKLE)
Texture2D<float4> TexProjNormalSampler : register(t8);
#		endif

Texture2D<float4> TexBackLightSampler : register(t9);

#		if defined(PROJECTED_UV)
Texture2D<float4> TexProjDetail : register(t10);
#		endif

Texture2D<float4> TexCharacterLightProjNoiseSampler : register(t11);
Texture2D<float4> TexRimSoftLightWorldMapOverlaySampler : register(t12);

#		if defined(WORLD_MAP) && (defined(LODLANDSCAPE) || defined(LODLANDNOISE))
Texture2D<float4> TexWorldMapOverlaySnowSampler : register(t13);
#		endif

#	endif

#	if defined(LOD_LAND_BLEND)
Texture2D<float4> TexLandLodBlend1Sampler : register(t13);
Texture2D<float4> TexLandLodBlend2Sampler : register(t15);
#	elif defined(LODLANDNOISE)
Texture2D<float4> TexLandLodNoiseSampler : register(t15);
#	endif

Texture2D<float4> TexShadowMaskSampler : register(t14);

cbuffer PerTechnique : register(b0)
{
	float4 FogColor : packoffset(c0);           // Color in xyz, invFrameBufferRange in w
	float4 ColourOutputClamp : packoffset(c1);  // fLightingOutputColourClampPostLit in x, fLightingOutputColourClampPostEnv in y, fLightingOutputColourClampPostSpec in z
	float4 VPOSOffset : packoffset(c2);         // ???
};

cbuffer PerMaterial : register(b1)
{
	float4 LODTexParams : packoffset(c0);  // TerrainTexOffset in xy, LodBlendingEnabled in z
#	if !(defined(LANDSCAPE) && defined(TRUE_PBR))
	float4 TintColor : packoffset(c1);
	float4 EnvmapData : packoffset(c2);  // fEnvmapScale in x, 1 or 0 in y depending of if has envmask
	float4 ParallaxOccData : packoffset(c3);
	float4 SpecularColor : packoffset(c4);  // Shininess in w, color in xyz
	float4 SparkleParams : packoffset(c5);
	float4 MultiLayerParallaxData : packoffset(c6);  // Layer thickness in x, refraction scale in y, uv scale in zw
#	else
	float4 LandscapeTexture1GlintParameters : packoffset(c1);
	float4 LandscapeTexture2GlintParameters : packoffset(c2);
	float4 LandscapeTexture3GlintParameters : packoffset(c3);
	float4 LandscapeTexture4GlintParameters : packoffset(c4);
	float4 LandscapeTexture5GlintParameters : packoffset(c5);
	float4 LandscapeTexture6GlintParameters : packoffset(c6);
#	endif
	float4 LightingEffectParams : packoffset(c7);  // fSubSurfaceLightRolloff in x, fRimLightPower in y
	float4 IBLParams : packoffset(c8);

#	if !defined(TRUE_PBR)
	float4 LandscapeTexture1to4IsSnow : packoffset(c9);
	float4 LandscapeTexture5to6IsSnow : packoffset(c10);  // bEnableSnowMask in z, inverse iLandscapeMultiNormalTilingFactor in w
	float4 LandscapeTexture1to4IsSpecPower : packoffset(c11);
	float4 LandscapeTexture5to6IsSpecPower : packoffset(c12);
	float4 SnowRimLightParameters : packoffset(c13);  // fSnowRimLightIntensity in x, fSnowGeometrySpecPower in y, fSnowNormalSpecPower in z, bEnableSnowRimLighting in w
#	endif

#	if defined(TRUE_PBR) && defined(LANDSCAPE)
	float3 LandscapeTexture2PBRParams : packoffset(c9);
	float3 LandscapeTexture3PBRParams : packoffset(c10);
	float3 LandscapeTexture4PBRParams : packoffset(c11);
	float3 LandscapeTexture5PBRParams : packoffset(c12);
	float3 LandscapeTexture6PBRParams : packoffset(c13);
#	endif

	float4 CharacterLightParams : packoffset(c14);
	// VR is [9] instead of [15]

	uint PBRFlags : packoffset(c15.x);
	float3 PBRParams1 : packoffset(c15.y);  // roughness scale, displacement scale, specular level
	float4 PBRParams2 : packoffset(c16);    // subsurface color, subsurface opacity

	float4 MaterialObjectRGBScale : packoffset(c17);  // projected RGB scale and authored fuzz roughness
};

cbuffer PerGeometry : register(b2)
{
#	if !defined(VR)
	float3 DirLightDirection : packoffset(c0);
	float3 DirLightColor : packoffset(c1);
	float4 ShadowLightMaskSelect : packoffset(c2);
	float4 MaterialData : packoffset(c3);  // envmapLODFade in x, specularLODFade in y, alpha in z
	float AlphaTestRef : packoffset(c4);
	float3 EmitColor : packoffset(c4.y);
	float4 ProjectedUVParams : packoffset(c6);
	float4 SSRParams : packoffset(c7);
	float4 WorldMapOverlayParametersPS : packoffset(c8);
	float4 ProjectedUVParams2 : packoffset(c9);
	float4 ProjectedUVParams3 : packoffset(c10);  // fProjectedUVDiffuseNormalTilingScale in x, fProjectedUVNormalDetailTilingScale in y, EnableProjectedNormals in w
	row_major float3x4 DirectionalAmbient : packoffset(c11);
	float4 AmbientSpecularTintAndFresnelPower : packoffset(c14);  // Fresnel power in z, color in xyz
	float4 PointLightPosition[7] : packoffset(c15);               // point light radius in w
	float4 PointLightColor[7] : packoffset(c22);
	float2 NumLightNumShadowLight : packoffset(c29);
#	else
	// VR is [49] instead of [30]
	float3 DirLightDirection : packoffset(c0);
	float4 UnknownPerGeometry[12] : packoffset(c1);
	float3 DirLightColor : packoffset(c13);
	float4 ShadowLightMaskSelect : packoffset(c14);
	float4 MaterialData : packoffset(c15);  // envmapLODFade in x, specularLODFade in y, alpha in z
	float AlphaTestRef : packoffset(c16);
	float3 EmitColor : packoffset(c16.y);
	float4 ProjectedUVParams : packoffset(c18);
	float4 SSRParams : packoffset(c19);
	float4 WorldMapOverlayParametersPS : packoffset(c20);
	float4 ProjectedUVParams2 : packoffset(c21);
	float4 ProjectedUVParams3 : packoffset(c22);  // fProjectedUVDiffuseNormalTilingScale in x,	fProjectedUVNormalDetailTilingScale in y, EnableProjectedNormals in w
	row_major float3x4 DirectionalAmbient : packoffset(c23);
	float4 AmbientSpecularTintAndFresnelPower : packoffset(c26);  // Fresnel power in z, color in xyz
	float4 PointLightPosition[14] : packoffset(c27);              // point light radius in w
	float4 PointLightColor[7] : packoffset(c41);
	float2 NumLightNumShadowLight : packoffset(c48);
#	endif  // VR
};

#	if !defined(VR)
cbuffer AlphaTestRefBuffer : register(b11)
{
	float AlphaTestRefRS : packoffset(c0);
}
#	endif

#	include "Common/LightingFlags.hlsli"

float GetSoftLightMultiplier(float angle)
{
	float softLightParam = saturate((LightingEffectParams.x + angle) / (1 + LightingEffectParams.x));
	float arg1 = (softLightParam * softLightParam) * (3 - 2 * softLightParam);
	float clampedAngle = saturate(angle);
	float arg2 = (clampedAngle * clampedAngle) * (3 - 2 * clampedAngle);
	float softLigtMul = saturate(arg1 - arg2);
	return softLigtMul;
}

float GetRimLightMultiplier(float3 L, float3 V, float3 N)
{
	float NdotV = saturate(dot(N, V));
	return exp2(LightingEffectParams.y * log2(1 - NdotV)) * saturate(dot(V, -L));
}

#	if !defined(TRUE_PBR)
float ProcessSparkleColor(float color)
{
	return SparkleParams.y > 0 ? exp2(SparkleParams.y * log2(min(1, abs(color)))) : 1.0;
}

float3 GetLightSpecularInput(PS_INPUT input, float3 L, float3 V, float3 N, float3 lightColor, float shininess, float2 uv)
{
	float3 H = normalize(V + L);
	float HdotN = 1.0;
#		if defined(ANISO_LIGHTING)
	float3 AN = normalize(N * 0.5 + float3(input.TBN0.z, input.TBN1.z, input.TBN2.z));
	float LdotAN = dot(AN, L);
	float HdotAN = dot(AN, H);
	HdotN = 1 - min(1, abs(LdotAN - HdotAN));
#		else
	HdotN = saturate(dot(H, N));
#		endif

#		if defined(SPARKLE)
	float lightColorMultiplier = 0;
#		else
	float lightColorMultiplier = HdotN;
#		endif
	if (Lighting::HasSpecular())
		lightColorMultiplier = shininess > 0.0 ? exp2(shininess * log2(HdotN)) : 1.0;

#		if defined(ANISO_LIGHTING)
	lightColorMultiplier *= 0.7 * max(0, L.z);
#		endif

#		if defined(SPARKLE) && !defined(SNOW)
	float sparkleColor = 3.0;
	// Nonpositive color power gives unit response for each of the three samples.
	[branch] if (SparkleParams.y > 0)
	{
		float3 sparkleUvScale = exp2(float3(1.3, 1.6, 1.9) * log2(abs(SparkleParams.x)).xxx);

		float sparkleColor1 = TexProjDetail.Sample(SampProjDetailSampler, uv * sparkleUvScale.xx).z;
		float sparkleColor2 = TexProjDetail.Sample(SampProjDetailSampler, uv * sparkleUvScale.yy).z;
		float sparkleColor3 = TexProjDetail.Sample(SampProjDetailSampler, uv * sparkleUvScale.zz).z;
		sparkleColor = ProcessSparkleColor(sparkleColor1) + ProcessSparkleColor(sparkleColor2) + ProcessSparkleColor(sparkleColor3);
	}
	float VdotN = dot(V, N);
	V += N * -(2 * VdotN);
	float sparkleMultiplier = (SparkleParams.w > 0 ? exp2(SparkleParams.w * log2(saturate(dot(V, -L)))) : 1.0) * (SparkleParams.z * sparkleColor);
	sparkleMultiplier = sparkleMultiplier >= 0.5 ? 1 : 0;
	lightColorMultiplier += sparkleMultiplier * HdotN;
#		endif

	return lightColor * lightColorMultiplier;
}
#	endif

float3 TransformNormal(float3 normal)
{
	return normal * 2 + -1.0.xxx;
}

float GetLodLandBlendParameter(float3 color)
{
	float result = saturate(1.6666666 * (dot(color, 0.55.xxx) - 0.4));
	result = ((result * result) * (3 - result * 2));
#	if !defined(WORLD_MAP)
	result *= 0.8;
#	endif
	return result;
}

float GetLodLandBlendMultiplier(float parameter, float mask)
{
	return 0.8333333 * (parameter * (0.37 - mask) + mask) + 0.37;
}

float GetLandSnowMaskValue(float alpha)
{
#	if !defined(TRUE_PBR)
	return alpha * LandscapeTexture5to6IsSnow.z + (1 + -LandscapeTexture5to6IsSnow.z);
#	else
	return 0;
#	endif
}

float3 GetLandNormal(float landSnowMask, float3 normal, float2 uv, SamplerState sampNormal, Texture2D<float4> texNormal)
{
	float3 landNormal = TransformNormal(normal);
#	if defined(SNOW) && !defined(TRUE_PBR)
	if (landSnowMask > 1e-5 && LandscapeTexture5to6IsSnow.w != 1.0) {
		float3 snowNormal =
			float3(-1, -1, 1) *
			TransformNormal(texNormal.Sample(sampNormal, LandscapeTexture5to6IsSnow.ww * uv).xyz);
		landNormal.z += 1;
		float normalProjection = dot(landNormal, snowNormal);
		snowNormal = landNormal * normalProjection.xxx - snowNormal * landNormal.z;
		return normalize(snowNormal);
	} else {
		return landNormal;
	}
#	else
	return landNormal;
#	endif
}

#	if defined(SNOW) && !defined(TRUE_PBR)
float3 GetSnowSpecularColor(PS_INPUT input, float3 worldNormal, float3 viewDirection)
{
	if (SnowRimLightParameters.w > 1e-5) {
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
		float3 modelGeometryNormal = float3(0, 0, 1);
#		else
		float3 modelGeometryNormal = normalize(float3(input.TBN0.z, input.TBN1.z, input.TBN2.z));
#		endif
		float normalFactor = 1 - saturate(dot(worldNormal, viewDirection));
		float geometryNormalFactor = 1 - saturate(dot(modelGeometryNormal, viewDirection));
		return (SnowRimLightParameters.x * (exp2(SnowRimLightParameters.y * log2(geometryNormalFactor)) * exp2(SnowRimLightParameters.z * log2(normalFactor)))).xxx;
	} else {
		return 0.0.xxx;
	}
}
#	endif

#	if defined(FACEGEN)
float3 GetFacegenBaseColor(float3 rawBaseColor, float2 uv)
{
	float3 detailColor = TexDetailSampler.Sample(SampDetailSampler, uv).xyz;
	detailColor = float3(3.984375, 3.984375, 3.984375) * (float3(0.00392156886, 0, 0.00392156886) + detailColor);
	float3 tintColor = TexTintSampler.Sample(SampTintSampler, uv).xyz;
	tintColor = tintColor * rawBaseColor * 2.0.xxx;
	tintColor = tintColor - tintColor * rawBaseColor;
	return (rawBaseColor * rawBaseColor + tintColor) * detailColor;
}
#	endif

#	if defined(FACEGEN_RGB_TINT)
float3 GetFacegenRGBTintBaseColor(float3 rawBaseColor, float2 uv)
{
	float3 tintColor = TintColor.xyz * rawBaseColor * 2.0.xxx;
	tintColor = tintColor - tintColor * rawBaseColor;
	return float3(1.01171875, 0.99609375, 1.01171875) * (rawBaseColor * rawBaseColor + tintColor);
}
#	endif

#	if defined(WORLD_MAP)
float3 GetWorldMapNormal(PS_INPUT input, float3 rawNormal, float3 baseColor)
{
	float3 normal = normalize(rawNormal);
#		if defined(MODELSPACENORMALS)
	float3 worldMapNormalSrc = normal.xyz;
#		else
	float3 worldMapNormalSrc = float3(input.TBN0.z, input.TBN1.z, input.TBN2.z);
#		endif
	float3 worldMapNormal = 7.0.xxx * (-0.2.xxx + abs(normalize(worldMapNormalSrc)));
	worldMapNormal = max(0.01.xxx, worldMapNormal * worldMapNormal * worldMapNormal);
	worldMapNormal /= dot(worldMapNormal, 1.0.xxx);
	float3 worldMapColor1 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.yz).xyz;
	float3 worldMapColor2 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.xz).xyz;
	float3 worldMapColor3 = TexRimSoftLightWorldMapOverlaySampler.Sample(SampRimSoftLightWorldMapOverlaySampler, WorldMapOverlayParametersPS.xx * input.InputPosition.xy).xyz;
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float3 worldMapSnowColor1 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.yz).xyz;
	float3 worldMapSnowColor2 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.xz).xyz;
	float3 worldMapSnowColor3 = TexWorldMapOverlaySnowSampler.Sample(SampWorldMapOverlaySnowSampler, WorldMapOverlayParametersPS.ww * input.InputPosition.xy).xyz;
#		endif
	float3 worldMapColor = worldMapNormal.xxx * worldMapColor1 + worldMapNormal.yyy * worldMapColor2 + worldMapNormal.zzz * worldMapColor3;
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float3 worldMapSnowColor = worldMapSnowColor1 * worldMapNormal.xxx + worldMapSnowColor2 * worldMapNormal.yyy + worldMapSnowColor3 * worldMapNormal.zzz;
	float snowMultiplier = GetLodLandBlendParameter(baseColor);
	worldMapColor = snowMultiplier * (worldMapSnowColor - worldMapColor) + worldMapColor;
#		endif
	worldMapColor = normalize(2.0.xxx * (-0.5.xxx + (worldMapColor)));
#		if defined(LODLANDNOISE) || defined(LODLANDSCAPE)
	float worldMapLandTmp = saturate(19.9999962 * (rawNormal.z - 0.95));
	worldMapLandTmp = saturate(-(worldMapLandTmp * worldMapLandTmp) * (worldMapLandTmp * -2 + 3) + 1.5);
	float3 worldMapLandTmp1 = normalize(normal.zxy * float3(1, 0, 0) - normal.yzx * float3(0, 0, 1));
	float3 worldMapLandTmp2 = normalize(worldMapLandTmp1.yzx * normal.zxy - worldMapLandTmp1.zxy * normal.yzx);
	float3 worldMapLandTmp3 = normalize(worldMapColor.xxx * worldMapLandTmp1 + worldMapColor.yyy * worldMapLandTmp2 + worldMapColor.zzz * normal.xyz);
	float worldMapLandTmp4 = dot(worldMapLandTmp3, worldMapLandTmp3);
	if (worldMapLandTmp4 > 0.999 && worldMapLandTmp4 < 1.001) {
		normal.xyz = worldMapLandTmp * (worldMapLandTmp3 - normal.xyz) + normal.xyz;
	}
#		else
	normal.xyz = normalize(
		WorldMapOverlayParametersPS.zzz * (rawNormal.xyz - worldMapColor.xyz) + worldMapColor.xyz);
#		endif
	return normal;
}

float3 GetWorldMapBaseColor(float3 originalBaseColor, float3 rawBaseColor, float texProjTmp)
{
#		if defined(LODOBJECTS) && !defined(PROJECTED_UV)
	return rawBaseColor;
#		endif
#		if defined(LODLANDSCAPE) || defined(LODOBJECTSHD) || defined(LODLANDNOISE)
	float lodMultiplier = GetLodLandBlendParameter(originalBaseColor.xyz);
#		elif defined(LODOBJECTS) && defined(PROJECTED_UV)
	float lodMultiplier = saturate(10 * texProjTmp);
#		else
	float lodMultiplier = 1;
#		endif
#		if defined(LODOBJECTS)
	float4 lodColorMul = lodMultiplier.xxxx * float4(0.269999981, 0.281000018, 0.441000015, 0.441000015) + float4(0.0780000091, 0.09799999, -0.0349999964, 0.465000004);
	float4 lodColor = lodColorMul.xyzw * 2.0.xxxx;
	lodColor.xyz = Color::Diffuse(lodColor.xyz);
	bool useLodColorZ = lodColorMul.w > 0.5;
	lodColor.xyz = max(lodColor.xyz, rawBaseColor.xyz);
	lodColor.w = useLodColorZ ? lodColor.z : min(lodColor.w, rawBaseColor.z);
	return (0.5 * lodMultiplier).xxx * (lodColor.xyw - rawBaseColor.xyz) + rawBaseColor;
#		else
	float4 lodColorMul = lodMultiplier.xxxx * float4(0.199999988, 0.441000015, 0.269999981, 0.281000018) + float4(0.300000012, 0.465000004, 0.0780000091, 0.09799999);
	float3 lodColor = lodColorMul.zwy * 2.0.xxx;
	lodColor.xyz = Color::Diffuse(lodColor.xyz);
	lodColor.xy = max(lodColor.xy, rawBaseColor.xy);
	lodColor.z = lodColorMul.y > 0.5 ? max((lodMultiplier * 0.441 + -0.0349999964) * 2, rawBaseColor.z) : min(lodColor.z, rawBaseColor.z);
	return lodColorMul.xxx * (lodColor - rawBaseColor.xyz) + rawBaseColor;
#		endif
}
#	endif

float GetSnowParameterY(float texProjTmp, float alpha)
{
	if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::BaseObjectIsSnow) {
		return min(1, texProjTmp + alpha);
	}
	return texProjTmp;
}

#	if defined(LOD)
#		undef EXTENDED_MATERIALS
#		undef WATER_BLENDING
#		undef LIGHT_LIMIT_FIX
#		undef WETNESS_EFFECTS
#		undef DYNAMIC_CUBEMAPS
#		undef WATER_EFFECTS
#	endif

#	if defined(WORLD_MAP)
#		undef CLOUD_SHADOWS
#		undef SKYLIGHTING
#	endif

#	if defined(SKYLIGHTING)
#		define SKYLIGHTING_SHADOW_VIS
#	endif

#	include "Common/LightingCommon.hlsli"

#	if defined(WATER_EFFECTS)
#		include "WaterEffects/WaterCaustics.hlsli"
#	endif

#	if defined(EYE)
#		undef WETTERNESS
#		undef WETNESS_EFFECTS
#	endif

#	if defined(EXTENDED_MATERIALS) && !defined(LOD) && (defined(PARALLAX) || defined(LANDSCAPE) || defined(ENVMAP) || defined(TRUE_PBR))
#		define EMAT
#	endif

#	if defined(EMAT) && (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE))
#		define EMAT_ENVMAP
#	endif

#	if defined(DYNAMIC_CUBEMAPS)
#		include "DynamicCubemaps/DynamicCubemaps.hlsli"
#	endif

#	if defined(TRUE_PBR)
#		include "Common/PBR.hlsli"
#	endif

#	if defined(LANDSCAPE) && defined(LANDSCAPE_SEAMS)
#		include "Common/LandscapeSeams.hlsli"
#	endif

#	if defined(EMAT)
#		include "ExtendedMaterials/ExtendedMaterials.hlsli"
#	endif

#	if defined(SCREEN_SPACE_SHADOWS)
#		include "ScreenSpaceShadows/ScreenSpaceShadows.hlsli"
#	endif

#	if defined(LIGHT_LIMIT_FIX)
#		include "LightLimitFix/LightLimitFix.hlsli"
#	endif

#	if defined(ISL) && defined(LIGHT_LIMIT_FIX)
#		include "InverseSquareLighting/InverseSquareLighting.hlsli"
#	endif

#	if defined(TREE_ANIM)
#		undef WETNESS_EFFECTS
#	endif

#	if defined(WETTERNESS)
#		define CS_WETNESS_SETTINGS SharedData::wetternessSettings
#		include "Wetterness/WetternessLighting.hlsli"
#		include "Wetterness/PuddleMask.hlsli"
#		include "Wetterness/RainFilm.hlsli"
#		define CS_TEX_PRECIP_OCCLUSION Wetterness::TexPrecipOcclusion
#		define CS_GET_RAIN_DROPS(worldPos, time, normal, strength) Wetterness::GetRainDrops(worldPos, time, normal, strength)
#		define CS_REORIENT_NORMAL(n1, n2) Wetterness::ReorientNormal(n1, n2)
#	elif defined(WETNESS_EFFECTS)
#		define CS_WETNESS_SETTINGS SharedData::wetnessEffectsSettings
#		include "WetnessEffects/WetnessEffects.hlsli"
#		define CS_TEX_PRECIP_OCCLUSION WetnessEffects::TexPrecipOcclusion
#		define CS_GET_RAIN_DROPS(worldPos, time, normal, strength) WetnessEffects::GetRainDrops(worldPos, time, normal, strength)
#		define CS_REORIENT_NORMAL(n1, n2) WetnessEffects::ReorientNormal(n1, n2)
#	endif

#	if defined(TERRAIN_BLENDING)
#		include "TerrainBlending/TerrainBlending.hlsli"
#	endif

#	if defined(DEFERRED) && !defined(LANDSCAPE) && defined(TERRAIN_BLENDING_OBJECTS)
#		include "TerrainBlending/Surface.hlsli"
#	endif

#	if defined(SKYLIGHTING)
#		include "Skylighting/Skylighting.hlsli"
#	endif

#	if defined(SNOW_COVER)
#		include "SnowCover/SnowCover.hlsli"
#	endif
#	if defined(WETTERNESS)
#		include "Wetterness/Drying.hlsli"
#		include "Wetterness/SnowMelt.hlsli"
#	endif

#	if defined(VR)
#		include "Common/FoveatedShaderDetail.hlsli"
#	endif

#	if defined(CS_SKIN)
#		include "Skin/Skin.hlsli"
#	endif

#	if defined(CS_HAIR_SHADING)
#		include "Hair/Hair.hlsli"
#	endif

#	if defined(LANDSCAPE)
#		include "Common/LightingLandscape.hlsli"
#	endif

#	if defined(TERRAIN_VARIATION) && (defined(LANDSCAPE) || defined(LOD_LAND_BLEND) || (defined(LOD_BLENDING) && defined(LODLANDSCAPE)))
#		include "TerrainVariation/TerrainVariation.hlsli"
#	endif

#	include "Common/LightingMeshSampling.hlsli"

#	if defined(EXTENDED_TRANSLUCENCY) && !(defined(LOD) || defined(SKIN) || defined(HAIR) || defined(EYE) || defined(TREE_ANIM) || defined(LODOBJECTSHD) || defined(LODOBJECTS) || defined(DEPTH_WRITE_DECALS))
#		include "ExtendedTranslucency/ExtendedTranslucency.hlsli"
#		define ANISOTROPIC_ALPHA
#	endif

#	define LinearSampler SampColorSampler

#	include "Common/ShadowSampling.hlsli"

#	if defined(IBL)
#		include "IBL/IBL.hlsli"
#	endif

#	include "Common/LightingEval.hlsli"

#	if defined(WETNESS_EFFECTS)
#		define CS_GET_WETNESS_INDIRECT(lobeWeights, wetnessNormal, wetRoughness, indirectContext) GetWetnessIndirectLobeWeights(lobeWeights, wetnessNormal, wetRoughness, indirectContext)
#	endif

bool IsFiniteFloat3(float3 v)
{
	return all(Finite::IsFinite(v));
}

float3 SanitizeFloat3(float3 v)
{
	return IsFiniteFloat3(v) ? v : 0.0.xxx;
}

float3 SanitizeSceneColor(float3 v)
{
	// Attenuation and composition retain HDR headroom until the storage boundary.
	return AdaptiveBalanceColorBounds::Output(SanitizeFloat3(v));
}

float3 SafeNormalize3(float3 v, float3 fallback)
{
	float lenSq = dot(v, v);
	return (lenSq > EPSILON_DIVISION && lenSq == lenSq && lenSq < 1.0e16) ? v * rsqrt(lenSq) : fallback;
}

#	if defined(VR)  // shader detail foveation
float GetVRFoveatedDetailWeight(float mode, float2 eyeUv, uint eyeIndex)
{
	float2 centerOffset = eyeIndex == 0 ? SharedData::VRFoveationCenterOffsets.xy : SharedData::VRFoveationCenterOffsets.zw;
	float centerScale = SharedData::VRFoveationData0.x;
	float centerFeather = SharedData::VRFoveationData0.y;
	float centerHorizontalScale = SharedData::VRFoveationData0.z;
	return FoveatedEvaluateShaderDetailWeight(
		mode,
		eyeUv,
		centerScale,
		centerFeather,
		centerHorizontalScale,
		centerOffset);
}

bool ShouldEvaluateVRFoveatedDetail(float detailWeight)
{
	return FoveatedIsShaderDetailActive(detailWeight);
}

float GetVRLightingAuxiliaryDetailWeight(float2 eyeUv, uint eyeIndex)
{
	return GetVRFoveatedDetailWeight(SharedData::VRFoveationData0.w, eyeUv, eyeIndex);
}

#		if defined(WETTERNESS)
float GetVRWetternessDynamicDetailWeight(float2 eyeUv, uint eyeIndex)
{
	return GetVRFoveatedDetailWeight(SharedData::VRFoveationModes.z, eyeUv, eyeIndex);
}
#		endif
#	endif  // defined(VR)

float ApplyVRLightingAuxiliaryShadowWeight(float shadow, float detailWeight)
{
#	if defined(VR)  // shader detail foveation
	const float unshadowed = 1.0f;
	return lerp(unshadowed, shadow, detailWeight);
#	else   // !defined(VR)
	float passthroughShadow = shadow;
	return passthroughShadow;
#	endif  // defined(VR)
}

float GetVRLightingAuxiliaryQuality(float fullQuality, float detailWeight)
{
#	if defined(VR)  // shader detail foveation
	float scaledQuality = fullQuality * detailWeight;
	return scaledQuality;
#	else   // !defined(VR)
	float unchangedQuality = fullQuality;
	return unchangedQuality;
#	endif  // defined(VR)
}

void ApplyVRLightingAuxiliaryOutputWeight(inout DirectLightingOutput lightingOutput, DirectLightingOutput baseOutput, float detailWeight)
{
#	if defined(VR)  // shader detail foveation
	lightingOutput.diffuse = lerp(baseOutput.diffuse, lightingOutput.diffuse, detailWeight);
	lightingOutput.specular = lerp(baseOutput.specular, lightingOutput.specular, detailWeight);
	lightingOutput.transmission = lerp(baseOutput.transmission, lightingOutput.transmission, detailWeight);
#		if defined(TRUE_PBR)
	lightingOutput.coatDiffuse = lerp(baseOutput.coatDiffuse, lightingOutput.coatDiffuse, detailWeight);
#		endif
#	endif  // defined(VR)
}

#	if defined(WETTERNESS) || defined(WETNESS_EFFECTS)
/** Rain beads belong to the exposed fur surface, rather than every inner shell. */
bool CanEvaluateSurfaceRainDrops(PS_INPUT input)
{
#		if defined(FUR_SHELLS)
	return input.FurShell <= 0.0 || input.FurShell >= FurShells::TipShell;
#		else
	return true;
#		endif
}
#	endif

#	if defined(WETTERNESS)
struct WetnessSurfaceState
{
	float enabled;
	float lightingStrength;
	float filmHighlightReduction;
	float rainFilmWeight;
	float rainFilmReflectionStrength;
	float3 normal;
	float glossinessSpecular;
	float highlightReflectanceScale;
	float directSpecularScale;
	float raindropRippleMask;
	float rainCubemapSuppression;
	float puddleSkyReflectionScale;
	float terrainIndirectNormalStability;
	float rainDarkeningAbsorption;
	float shoreDarkeningAbsorption;
	float shoreDarkeningMask;
	float surfaceDarkeningMask;
	float postRainBlend;
	float postRainOverridePhase;
	float postRainPuddleReflectionOverrideScale;
	float postRainCubemapGlareReductionFromClarity;
	float roughnessSpecular;
};

WetnessSurfaceState CreateWetnessSurfaceState(
	PS_INPUT input,
	float3 worldNormal,
	float3 vertexNormal,
	float3 viewPosition,
	float3 viewDirection,
	float waterHeight,
	bool inWorld,
	uint eyeIndex
#		if !defined(SKIN) && !defined(HAIR)
	,
	float3 surfaceBaseColor,
	float surfaceRoughness
#		endif
	,
	float vrWetternessDynamicDetailWeight,
	bool vrWetternessDynamicDetailEnabled
#		if defined(SKYLIGHTING)
	,
	sh2 skylightingSH
#		endif
#		if defined(TERRAIN_VARIATION) && defined(LANDSCAPE)
	,
	bool useTerrainVariation
#		endif
	,
	float2 snowMeltWetness = 0)
{
	// Initialize wetness parameters
	float wetSurfaceDarkeningMask = 0.0;
	float postRainBlend = 0.0;
	float postRainOverridePhase = 0.0;
	float postRainPuddleReflectionOverrideScale = 0.0;
	float postRainCubemapGlareReductionFromClarity = 0.0;
	float3 wetnessNormal = worldNormal;
	float wetnessGlossinessSpecular = 0.0;
	float wetHighlightReflectanceScale = 1.0;
	float wetDirectSpecularScale = 1.0;
	float raindropRippleMask = 0.0;
	float wetRainCubemapSuppression = 0.0;
	float wetPuddleSkyReflectionScale = 1.0;
	float terrainWetIndirectNormalStability = 0.0;
	float rainDarkeningAbsorption = 1.0;
	float shoreDarkeningAbsorption = 1.0;
	float waterRoughnessSpecular = 1.0;
	float wetnessLightingStrength = 0.0;
	float filmHighlightReduction = 0.0;
	float rainFilmWeight = 0.0;
	float rainFilmReflectionStrength = 0.0;
	float shoreHeightDelta = input.WorldPosition.z - waterHeight;
	const float wetSurfaceWaterlineExclusionHeight = 0.5;
	const bool wetSurfaceAllowed = shoreHeightDelta > wetSurfaceWaterlineExclusionHeight;
	// Keep puddle spawning farther away from the waterline than generic wet film.
	// This prevents standing-water puddle patterns from appearing on water surfaces.
	const float puddleWaterlineExclusionHeight = 12.0;
	const bool puddleSurfaceAllowed = shoreHeightDelta > puddleWaterlineExclusionHeight;
	float wetnessDistToWater = abs(shoreHeightDelta);
	float shoreRangeSafe = max(1.0, (float)CS_WETNESS_SETTINGS.ShoreRange);
	// Keep shore wetness continuous at the waterline. A hard height gate here creates
	// a near-1 to 0 transition that shows up as a thin dark contour on shore geometry.
	float shoreFactor = saturate(1.0 - (wetnessDistToWater / shoreRangeSafe));
	float shoreFactorAlbedo = (input.WorldPosition.z < waterHeight) ? 1.0 : shoreFactor;
	float shoreWetnessAlbedo = saturate(shoreFactorAlbedo * CS_WETNESS_SETTINGS.MaxShoreWetness);
	float shoreWetnessDarkeningMask = shoreWetnessAlbedo * shoreWetnessAlbedo;
	// This gate must remain uniform because model-space puddle normals use derivatives below.
	const bool wetnessEnabled = (CS_WETNESS_SETTINGS.EnableWetnessEffects != 0);

	[branch] if (wetnessEnabled)
	{
		float rainWetness = 0.0;
		float puddleWetness = 0.0;
		float raindropWetness = 0.0;
		float rainContactVisible = 0.0;
		float nonPuddleFilmMask = 1.0;
		float postRainPuddleWaterStrength = max(0.0, CS_WETNESS_SETTINGS.PostRainPuddleWaterStrength);
		// Packed control lane layout:
		// - PackedPostRainControl[0..9]: post-rain spec boost (derived from Post-Rain Water Clarity)
		// - PackedPostRainControl[10..19]: puddle sky/cubemap reflection scale
		// - PackedPostRainControl[20..29]: faster wet-film rain phase
		// - PackedPostRainControl[30]: preserve rain-film wetness while reducing highlights
		// - PackedRainReflectionControl[0..9]: post-rain cubemap glare reduction (derived from Post-Rain Water Clarity)
		// - PackedRainReflectionControl[10..19]: in-rain cubemap suppression (derived from Rain Reflection Balance)
		// - PackedRainReflectionControl[20..29]: in-rain wet-film specular boost (derived from Rain Reflection Balance)
		// - PackedRainReflectionControl[30]: occlusion projection validity flag
		// - PackedRainReflectionControl[31]: restrict puddles to nearly horizontal mesh surfaces
		uint packedPostRainControl = CS_WETNESS_SETTINGS.PackedPostRainControl;
#		if !defined(SKIN) && !defined(HAIR)
		const bool preserveWetnessHighlights = (packedPostRainControl & (1u << 30)) != 0;
#		else
		const bool preserveWetnessHighlights = false;
#		endif
		float postRainSpecBoostFromClarity = saturate((float)(packedPostRainControl & 0x3FFu) * (1.0 / 1023.0));
		float puddleSkyReflectionScale = saturate((float)((packedPostRainControl >> 10) & 0x3FFu) * (1.0 / 1023.0));
		float wetFilmRainingAmount = saturate((float)((packedPostRainControl >> 20) & 0x3FFu) * (1.0 / 1023.0));
		uint packedRainReflectionControl = CS_WETNESS_SETTINGS.PackedRainReflectionControl;
		postRainCubemapGlareReductionFromClarity = saturate((float)(packedRainReflectionControl & 0x3FFu) * (1.0 / 1023.0));
		float inRainCubemapSuppressionFromBalance = saturate((float)((packedRainReflectionControl >> 10) & 0x3FFu) * (1.0 / 1023.0));
		float inRainFilmSpecularBoostFromBalance = saturate((float)((packedRainReflectionControl >> 20) & 0x3FFu) * (1.0 / 1023.0));
		const bool hasOcclusionViewProj = (packedRainReflectionControl & (1u << 30)) != 0;
		const bool restrictPuddleSlopes = (packedRainReflectionControl & (1u << 31)) != 0;
		float wetnessDistanceFadeRange = max(1.0, asfloat(CS_WETNESS_SETTINGS.WetnessDistanceFadeRangePacked));
		float wetnessDistanceFade = lerp(1.0, 0.0, saturate(viewPosition.z / wetnessDistanceFadeRange));
		float rainContactWetnessScale = max(0.0, CS_WETNESS_SETTINGS.RainContactWetnessScale);
#		if !defined(SKINNED) && defined(MODELSPACENORMALS)
		float flatSurfacePuddleMask = 0.0;
		bool needsPuddleSlope = CS_WETNESS_SETTINGS.PuddleWetness > 0.0;
#			if defined(SNOW_COVER)
		needsPuddleSlope = needsPuddleSlope || SharedData::snowMeltSettings.enabled != 0;
#			endif
		// Position derivatives must precede spatially divergent puddle/exposure branches.
		[branch] if (restrictPuddleSlopes && needsPuddleSlope)
		{
			flatSurfacePuddleMask = Wetterness::GetGeometricPuddleMask(-cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
		}
#		endif

		// Calculate wetness angle and occlusion
		float minWetnessValue = CS_WETNESS_SETTINGS.MinRainWetness;
		float minWetnessAngle = saturate(max(minWetnessValue, worldNormal.z));
#		if !defined(MODELSPACENORMALS)
		float rainSurfaceUpness = saturate(vertexNormal.z);
#		else
		float rainSurfaceUpness = saturate(worldNormal.z);
#		endif
		const float rainingAmount = saturate(CS_WETNESS_SETTINGS.Raining);
		const float inRainBlend = smoothstep(0.05, 0.35, rainingAmount);
		const float wetFilmInRainBlend = max(inRainBlend, smoothstep(0.05, 0.35, wetFilmRainingAmount));
		const float wetFilmPostRainBlend = 1.0 - smoothstep(0.02, 0.20, max(rainingAmount, wetFilmRainingAmount));

		// Surface classification used for both in-rain response and post-rain drying.
		float vegetationFactor = 0.0;
		float stoneFactor = 0.0;
		float dirtFactor = 1.0;
#		if !defined(SKIN) && !defined(HAIR)
		float3 dryingWeights = Wetterness::GetSurfaceDryingWeights(surfaceBaseColor, surfaceRoughness);
		stoneFactor = dryingWeights.x;
		vegetationFactor = dryingWeights.y;
		dirtFactor = dryingWeights.z;
		// Absorption classification only contributes to the two darkening channels.
		[branch] if (CS_WETNESS_SETTINGS.WetDarkeningStrength != 0.0 || CS_WETNESS_SETTINGS.ShorePersistentDarkeningStrength != 0.0)
		{
			float surfaceBrightness = dot(surfaceBaseColor, float3(0.299, 0.587, 0.114));
			float surfaceMaxChannel = max(surfaceBaseColor.r, max(surfaceBaseColor.g, surfaceBaseColor.b));
			float surfaceMinChannel = min(surfaceBaseColor.r, min(surfaceBaseColor.g, surfaceBaseColor.b));
			float surfaceChroma = surfaceMaxChannel - surfaceMinChannel;
			float surfaceWarmth = saturate(surfaceBaseColor.r - surfaceBaseColor.b + 0.20 * surfaceBaseColor.g);
			float grassDarkeningFactor = vegetationFactor;
			float remainingDarkeningSurface = saturate(1.0 - grassDarkeningFactor);
			float sandDarkeningFactor =
				smoothstep(0.42, 0.78, surfaceBrightness) *
				smoothstep(0.02, 0.18, surfaceWarmth) *
				(1.0 - smoothstep(0.14, 0.32, surfaceChroma)) *
				saturate(surfaceRoughness * 1.15) *
				remainingDarkeningSurface;
			remainingDarkeningSurface = saturate(remainingDarkeningSurface - sandDarkeningFactor);
			float woodDarkeningFactor =
				smoothstep(0.06, 0.24, surfaceWarmth) *
				smoothstep(0.08, 0.28, surfaceChroma) *
				(1.0 - smoothstep(0.58, 0.86, surfaceBrightness)) *
				saturate(1.0 - surfaceBaseColor.g * 0.75) *
				remainingDarkeningSurface;
			remainingDarkeningSurface = saturate(remainingDarkeningSurface - woodDarkeningFactor);
			float stoneDarkeningFactor = saturate(stoneFactor) * remainingDarkeningSurface;
			remainingDarkeningSurface = saturate(remainingDarkeningSurface - stoneDarkeningFactor);
			float dirtDarkeningFactor = remainingDarkeningSurface;
			rainDarkeningAbsorption = saturate(
				stoneDarkeningFactor * 0.45 +
				woodDarkeningFactor * 0.62 +
				grassDarkeningFactor * 0.78 +
				sandDarkeningFactor * 0.90 +
				dirtDarkeningFactor);
			shoreDarkeningAbsorption = rainDarkeningAbsorption;
		}
#		endif
#		if defined(SKYLIGHTING)
		float wetnessOcclusion = 0.0;
		float openSkyVisibility = 0.0;
		if (inWorld) {
			float wetnessOcclusionBase = saturate(SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1)));
			openSkyVisibility = wetnessOcclusionBase;
			// Keep skylighting influence subtle for wetness so probe refresh latency does not
			// create a player-following dark spotlight on terrain.
			float wetnessOcclusionStable = max(wetnessOcclusionBase, 0.90);
			wetnessOcclusion = lerp(1.0, wetnessOcclusionStable, 0.12);
		}
#		else
		float wetnessOcclusion = inWorld;
		float openSkyVisibility = inWorld;
#		endif
		float roofWetnessExposure = saturate(openSkyVisibility * 2.0);
		// Keep rain coverage from collapsing in overcast/rainy lighting.
		wetnessOcclusion = lerp(wetnessOcclusion, max(wetnessOcclusion, 0.82), inRainBlend);

		// Surface drying response should mainly act after rain has mostly stopped.
		postRainBlend = 1.0 - smoothstep(0.02, 0.20, rainingAmount);
		float surfaceDryingPower = 1.0;
		float stoneDryingHours = clamp(CS_WETNESS_SETTINGS.StoneDryingMultiplier, 1.0, 24.0);
		float dirtDryingHours = clamp(CS_WETNESS_SETTINGS.DirtDryingMultiplier, 1.0, 24.0);
		float grassDryingHours = clamp(CS_WETNESS_SETTINGS.GrassDryingMultiplier, 1.0, 24.0);
		float stoneDryingPower = 24.0 / stoneDryingHours;
		float dirtDryingPower = 24.0 / dirtDryingHours;
		float grassDryingPower = 24.0 / grassDryingHours;
		float dryingOverrideAmount = abs(stoneDryingPower - 1.0) +
		                             abs(dirtDryingPower - 1.0) +
		                             abs(grassDryingPower - 1.0);
		[branch] if (postRainBlend > 0.0 && dryingOverrideAmount > 1e-3)
		{
			// Surface response model for post-rain drying:
			// stone/wood first, grass next, dirt last (via per-surface drying times in hours).
			float surfaceDryingMultiplier =
				stoneFactor * stoneDryingPower +
				dirtFactor * dirtDryingPower +
				vegetationFactor * grassDryingPower;

#		if defined(SKIN) || defined(HAIR)
			surfaceDryingMultiplier = dirtDryingPower;
#		endif

			surfaceDryingMultiplier = max(surfaceDryingMultiplier, 0.05);
			surfaceDryingPower = lerp(1.0, surfaceDryingMultiplier, postRainBlend);
		}

		// Calculate raindrop effects
		float4 raindropInfo = float4(0, 0, 1, 0);
		float raindropRange = max(1.0, CS_WETNESS_SETTINGS.RaindropFxRange);
		float maxRainDropDistance = raindropRange * raindropRange * 3.0;
		float rainDropDistance = dot(viewPosition, viewPosition);
		float distanceFadeout = saturate((1.0 - saturate(rainDropDistance / maxRainDropDistance)) * 3.0);
		float localRainOcclusion = 1.0;
		float puddleRainExposure = 1.0;
		const bool raindropFxActive =
			rainSurfaceUpness > 0.05 &&
			CS_WETNESS_SETTINGS.Raining > 0.0f &&
			(CS_WETNESS_SETTINGS.EnableRaindropFx != 0) &&
			openSkyVisibility > 0.5 &&
			(rainDropDistance < maxRainDropDistance);
		const bool surfaceRainExposureNeeded = CS_WETNESS_SETTINGS.PuddleWetness != 0.0 ||
		                                       (!preserveWetnessHighlights && wetFilmInRainBlend != 0.0);
		// Drying film without puddles does not consume precipitation exposure; rain beads still do.
		[branch] if (surfaceRainExposureNeeded || (raindropFxActive && vrWetternessDynamicDetailEnabled))
		{
			const float puddleOcclusionPhase = saturate(max(inRainBlend, postRainBlend));
			float roofLikeMask = smoothstep(0.35, 0.92, 1.0 - saturate(openSkyVisibility));
			const bool raindropOcclusionNeeded = raindropFxActive && vrWetternessDynamicDetailEnabled && inRainBlend > 0.0;
			const bool shelterOcclusionNeeded = puddleOcclusionPhase * roofLikeMask > 1e-3;
			if ((raindropOcclusionNeeded || shelterOcclusionNeeded) && hasOcclusionViewProj) {
				float4 precipOcclusionTexCoord = mul(CS_WETNESS_SETTINGS.OcclusionViewProj, float4(input.WorldPosition.xyz, 1));
				precipOcclusionTexCoord.y = -precipOcclusionTexCoord.y;
				float2 precipOcclusionUV = precipOcclusionTexCoord.xy * 0.5 + 0.5;
				float2 clampedPrecipOcclusionUV = saturate(precipOcclusionUV);
				float2 occlusionOutsideDelta = abs(precipOcclusionUV - clampedPrecipOcclusionUV);
				float occlusionDomainBlend = saturate(1.0 - max(occlusionOutsideDelta.x, occlusionOutsideDelta.y) * 8.0);
				float precipOcclusionZ = CS_TEX_PRECIP_OCCLUSION.SampleLevel(SampColorSampler, clampedPrecipOcclusionUV, 0).x;
				float2 occlusionUvMargin = min(clampedPrecipOcclusionUV, 1.0 - clampedPrecipOcclusionUV);
				float occlusionEdgeFade = saturate(min(occlusionUvMargin.x, occlusionUvMargin.y) * 16.0);
				float occlusionValidity = occlusionDomainBlend * occlusionEdgeFade;
				float occlusionPass = (precipOcclusionTexCoord.z < precipOcclusionZ + 0.05) ? 1.0 : 0.0;
				localRainOcclusion = lerp(1.0, occlusionPass, occlusionValidity);
			}
			// Rain beads use strict occlusion; broad surface wetness softens it on open ground.
			float puddleOcclusionSoft = lerp(0.72, 1.0, localRainOcclusion);
			float puddleOcclusion = lerp(puddleOcclusionSoft, localRainOcclusion, roofLikeMask);
			float puddleOcclusionInfluence = roofLikeMask * roofLikeMask;
			puddleRainExposure = lerp(1.0, puddleOcclusion, puddleOcclusionPhase * puddleOcclusionInfluence);
			[branch] if (inRainBlend > 0.0)
			{
				// Open-sky bypass for puddles: use up-facing slope + ambient sky visibility,
				// independent of direct sun intensity, so cloudy weather still qualifies.
				float openSkyUpness = smoothstep(0.55, 0.96, rainSurfaceUpness);
				float openSkyAmbient = smoothstep(0.35, 0.75, saturate(openSkyVisibility));
				float openSkyMask = openSkyUpness * openSkyAmbient;
				puddleRainExposure = lerp(puddleRainExposure, 1.0, openSkyMask);
			}
		}
		if (raindropFxActive && vrWetternessDynamicDetailEnabled && CanEvaluateSurfaceRainDrops(input)) {
			float raindropFade = localRainOcclusion * distanceFadeout * vrWetternessDynamicDetailWeight;

			if (raindropFade > 0.0)
#		if defined(SKINNED)
				raindropInfo = CS_GET_RAIN_DROPS(input.ModelPosition.xyz, CS_WETNESS_SETTINGS.Time, worldNormal, raindropFade);
#		elif defined(DEFERRED)
				raindropInfo = CS_GET_RAIN_DROPS(input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz, CS_WETNESS_SETTINGS.Time, worldNormal, raindropFade);
#		else
				raindropInfo = CS_GET_RAIN_DROPS(!FrameBuffer::FrameParams.y ? input.ModelPosition.xyz : input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz, CS_WETNESS_SETTINGS.Time, worldNormal, raindropFade);
#		endif
			raindropInfo.w *= raindropFade;
		}
		raindropWetness = raindropInfo.w;

		// Calculate different wetness types
		rainWetness = CS_WETNESS_SETTINGS.Wetness * minWetnessAngle * CS_WETNESS_SETTINGS.MaxRainWetness;
		puddleWetness = CS_WETNESS_SETTINGS.PuddleWetness * minWetnessAngle;

		// In-rain surface onset order:
		// stone wets first, then dirt, then grass.
		const float stoneRainStage = smoothstep(0.02, 0.12, rainingAmount);
		const float dirtRainStage = smoothstep(0.10, 0.30, rainingAmount);
		const float grassRainStage = smoothstep(0.22, 0.50, rainingAmount);
		float surfaceRainCoverage = stoneFactor * stoneRainStage + dirtFactor * dirtRainStage + vegetationFactor * grassRainStage;
		// Prevent near-field "dry islands" while preserving onset order.
		surfaceRainCoverage = max(surfaceRainCoverage, 0.30 * inRainBlend);
		float inRainWetnessScale = lerp(0.90, 1.20, surfaceRainCoverage);
		rainWetness *= lerp(1.0, inRainWetnessScale, inRainBlend);
		puddleWetness *= lerp(1.0, inRainWetnessScale * 1.10, inRainBlend);
		puddleWetness *= puddleRainExposure;

#		if defined(SKIN) || defined(HAIR)
		float characterWetnessScale = 1.0f;
#			if defined(HAIR)
		characterWetnessScale = 0.8f;
#			endif
		rainWetness = CS_WETNESS_SETTINGS.SkinWetness * CS_WETNESS_SETTINGS.Wetness * characterWetnessScale;
		float characterWetnessSpecular = saturate(rainWetness);
#		endif

		float wetnessOcclusionMix = lerp(1.0, wetnessOcclusion, 0.35);
		rainWetness *= wetnessOcclusionMix;
		rainWetness *= roofWetnessExposure;
		puddleWetness *= wetnessOcclusionMix;

		// Apply per-surface post-rain drying response (neutral at multiplier=1.0).
		rainWetness = pow(saturate(rainWetness), surfaceDryingPower);
		// Keep puddle visual persistence decoupled from surface drying sliders.
		// Puddle timing is controlled by the CPU puddle timeline (manual or weather-driven puddle hours).
		puddleWetness = saturate(puddleWetness);
		rainWetness = max(rainWetness, saturate(snowMeltWetness.x * CS_WETNESS_SETTINGS.MaxRainWetness));
		puddleWetness = max(puddleWetness, snowMeltWetness.y);
		// Trim residual low-end surface gloss so drying reaches a visibly dry endpoint.
		float postRainDryCut = lerp(0.0, 0.08, postRainBlend);
		rainWetness = saturate((rainWetness - postRainDryCut) / max(1e-3, 1.0 - postRainDryCut));
		float rainFilmWetness = saturate(max(rainWetness, raindropWetness * inRainBlend));
		if (!wetSurfaceAllowed) {
			rainWetness = 0.0;
			// Fade the coating through shallow water so its reflection does not end at a contour.
			rainFilmWetness = preserveWetnessHighlights ? rainFilmWetness * smoothstep(-shoreRangeSafe, wetSurfaceWaterlineExclusionHeight, shoreHeightDelta) : 0.0;
			puddleWetness = 0.0;
#		if defined(SKIN) || defined(HAIR)
			characterWetnessSpecular = 0.0;
#		endif
		}
		if (!puddleSurfaceAllowed) {
			puddleWetness = 0.0;
		}

		float shoreWetness = shoreFactor * CS_WETNESS_SETTINGS.MaxShoreWetness;
		float rainContactMask = saturate(rainFilmWetness * wetnessDistanceFade);
		float rainContactSlopeMask = smoothstep(0.32, 0.95, rainSurfaceUpness);
		float rainContactBase = saturate(rainContactMask * rainContactSlopeMask);
#		if !defined(SKIN) && !defined(HAIR)
		[branch] if (preserveWetnessHighlights)
		{
			rainContactVisible = Wetterness::GetRainFilmAmount(rainContactBase, rainContactWetnessScale);
		}
		else
#		endif
		{
			float rainContactFilmScale = sqrt(max(0.0, rainContactWetnessScale)) * 1.35;
			rainContactVisible = saturate(rainContactBase * rainContactFilmScale);
		}

		// Calculate puddle effects
		// Keep broad rain-contact wetness separate from standing-water puddle formation.
		// Never form puddles on water surfaces.
		const bool puddleAllowed = puddleSurfaceAllowed;
		float puddle = 0.0;
		float puddleFootprintMask = 0.0;
		const float gameUnitsPerMeter = (1.0 / 0.01428);
		const float puddleRadiusMin = 0.15 * gameUnitsPerMeter;
		const float puddleRadiusMax = 50.0 * gameUnitsPerMeter;
#		if !defined(SKINNED)
		const bool puddleRuntimeActive = puddleAllowed && puddleWetness > 0.0 && wetnessDistanceFade > 0.0;
		if (puddleRuntimeActive) {
			float puddleMaxAngleSafe = max(CS_WETNESS_SETTINGS.PuddleMaxAngle, 1e-3);
			float puddleSlopeMask;
			[branch] if (restrictPuddleSlopes)
			{
#			if defined(MODELSPACENORMALS)
				puddleSlopeMask = flatSurfacePuddleMask;
#			else
				puddleSlopeMask = Wetterness::GetFlatSurfacePuddleMask(vertexNormal);
#			endif
			}
			else
			{
				float puddleSlopeStart = max(0.0, puddleMaxAngleSafe * 0.45);
				float puddleSlopeEnd = min(1.0, max(puddleSlopeStart + 1e-3, puddleMaxAngleSafe));
				puddleSlopeMask = smoothstep(puddleSlopeStart, puddleSlopeEnd, saturate(worldNormal.z));
			}
			// Slope gate is exact: if this is zero, downstream puddle/noise terms are guaranteed to be zero.
			if (puddleSlopeMask > 0.0) {
				[branch] if (CS_WETNESS_SETTINGS.PuddleMaskMode == Wetterness::PUDDLE_MASK_SIMPLE)
				{
					puddleFootprintMask = puddleSlopeMask;
					puddle = puddleWetness * puddleSlopeMask;
				}
				else
				{
					float puddleRadiusSafe = max(CS_WETNESS_SETTINGS.PuddleRadius, 1e-3);
					float puddleRadiusT = saturate((puddleRadiusSafe - puddleRadiusMin) / max(1e-3, puddleRadiusMax - puddleRadiusMin));
					float puddleFootprintT = sqrt(puddleRadiusT);
					float puddleFootprintThreshold = lerp(0.72, 0.20, puddleFootprintT);
					float puddleFootprintSoftness = lerp(0.08, 0.22, puddleFootprintT);

					float puddleLayoutSafe = clamp(CS_WETNESS_SETTINGS.PuddleLayout, 0.3, 10.0);
					float3 puddleCoordsBase = ((input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz) * 0.5 + 0.5) * 0.01;
					float layoutT = saturate((puddleLayoutSafe - 0.3) / 9.7);
					float layoutFrequency = lerp(0.75, 2.10, layoutT);
					float puddleNoiseSignal = Wetterness::GetPuddleNoiseSignal(
						puddleCoordsBase, puddleLayoutSafe, layoutT, layoutFrequency,
						CS_WETNESS_SETTINGS.PuddleMaskMode, SampColorSampler);
					float puddleSignal = puddleNoiseSignal;
					float puddleRadiusGate = smoothstep(
						puddleFootprintThreshold - puddleFootprintSoftness,
						puddleFootprintThreshold + puddleFootprintSoftness,
						puddleNoiseSignal);
					puddleSignal = puddleSignal * ((minWetnessAngle / puddleMaxAngleSafe) * CS_WETNESS_SETTINGS.MaxPuddleWetness * 0.25) + 0.5;
					float puddleBlend = puddleWetness;
					puddleFootprintMask = puddleRadiusGate * puddleSlopeMask;
					puddle = puddleSignal * puddleBlend * puddleSlopeMask * puddleRadiusGate;
				}
			}
		}
#		endif
		puddle *= puddleRainExposure;
		puddle *= roofWetnessExposure;
		// Match the old dev culling targets by fading puddle-driven wetness with view depth.
		puddle *= wetnessDistanceFade;
		float puddleDepthSignal = saturate(puddle);
		float puddleSpecularBase = puddleDepthSignal;

		float puddleSpecularBaseSaturated = saturate(puddleSpecularBase);
		float wetPuddleSpecular = puddleSpecularBaseSaturated;
		wetPuddleSpecular = lerp(wetPuddleSpecular, wetPuddleSpecular * shoreFactor, input.WorldPosition.z < waterHeight);
		// Thin rain-contact sheen: broad enough to show wet ground and raindrop hits,
		// but kept separate from standing-water puddles.
		float wetFilmFloorScale = max(0.0, CS_WETNESS_SETTINGS.WetFilmSpecularFloorScale);
		float wetFilmSpecular = rainContactVisible;
		[branch] if (rainContactVisible != 0.0 && !preserveWetnessHighlights)
		{
			float wetFilmFloorResponse = lerp(0.50, 1.45, saturate(wetFilmFloorScale * (1.0 / 3.0)));
			float wetFilmBalanceResponse = lerp(1.0, 1.25, inRainFilmSpecularBoostFromBalance * wetFilmInRainBlend);
			float wetFilmCombinedResponse = wetFilmFloorResponse * wetFilmBalanceResponse;
			// Limit only the balance boost so it cannot push thin film into the mirror-like range;
			// the wet-film floor remains authoritative.
			const float wetFilmCombinedResponseKnee = 1.21;
			const float wetFilmCombinedResponseLimit = 1.24;
			if (wetFilmBalanceResponse > 1.0 && wetFilmCombinedResponse > wetFilmCombinedResponseKnee) {
				float wetFilmCombinedResponseExcess = wetFilmCombinedResponse - wetFilmCombinedResponseKnee;
				float wetFilmCombinedResponseRange = wetFilmCombinedResponseLimit - wetFilmCombinedResponseKnee;
				float wetFilmCombinedResponseSoftened =
					wetFilmCombinedResponseKnee + wetFilmCombinedResponseExcess / (1.0 + wetFilmCombinedResponseExcess / wetFilmCombinedResponseRange);
				float wetFilmEffectiveCombinedResponse = max(
					wetFilmFloorResponse,
					min(wetFilmCombinedResponse, wetFilmCombinedResponseSoftened));
				wetFilmBalanceResponse = wetFilmEffectiveCombinedResponse / wetFilmFloorResponse;
			}
			float wetFilmRainExposure = lerp(1.0, puddleRainExposure, wetFilmInRainBlend * 0.10 * rainContactSlopeMask);
			wetFilmRainExposure = max(wetFilmRainExposure, lerp(1.0, 0.84, wetFilmInRainBlend));
			wetFilmSpecular = saturate(rainContactVisible * lerp(0.42, 0.78, wetFilmInRainBlend) * wetFilmRainExposure * wetFilmFloorResponse);
			wetFilmSpecular *= rainContactSlopeMask;
			wetFilmSpecular *= wetFilmBalanceResponse;
			// Keep post-rain readability focused on puddles rather than a broad uniform sheen.
			wetFilmSpecular *= lerp(1.0, 0.28, wetFilmPostRainBlend);
		}
		// Match the legacy Wetness Effects shore mask: no extra height or slope gate.
		float shoreWetnessSpecular = saturate(shoreWetness);
		float puddleWaterThreshold = lerp(CS_WETNESS_SETTINGS.PuddleMinWetness, CS_WETNESS_SETTINGS.PuddleMinWetness * 0.8, inRainBlend);
		float puddleWaterStart = min(puddleWaterThreshold, 0.98);
		float puddleWaterFull = lerp(0.78, 0.88, inRainBlend);
		puddleWaterFull = min(max(puddleWaterFull, puddleWaterStart + 0.08), 1.0);
		float deepPuddleMask = smoothstep(puddleWaterStart, puddleWaterFull, puddleSpecularBaseSaturated);
		float rainDarkeningMask = preserveWetnessHighlights ? rainContactVisible : rainContactBase;
		wetSurfaceDarkeningMask = saturate(max(max(rainDarkeningMask, puddleSpecularBaseSaturated), shoreWetnessDarkeningMask));
		float puddleCoverageMask = saturate(puddleFootprintMask * smoothstep(0.55, 0.85, puddleSpecularBaseSaturated));
		nonPuddleFilmMask = 1.0 - puddleCoverageMask;
		wetPuddleSkyReflectionScale = lerp(1.0, puddleSkyReflectionScale, puddleCoverageMask);
		float wetFilmSpecularNonPuddle = wetFilmSpecular * nonPuddleFilmMask;
		float shoreWetnessSpecularNonPuddle = shoreWetnessSpecular * nonPuddleFilmMask;
		float rainPuddlePhase = saturate(inRainBlend * deepPuddleMask);
		float postRainOverridePhaseCandidate = saturate(postRainBlend * smoothstep(0.36, 0.88, puddleDepthSignal));
		const bool postRainVisible =
			postRainBlend > 1e-4 &&
			max(max(postRainOverridePhaseCandidate, wetFilmSpecular), puddleSpecularBaseSaturated) > 1e-4;
		float postRainDirectScale = 1.0;
		float postRainGlossScale = 1.0;
		float postRainSpecBoostCurve = 0.0;
		float postRainMirrorMix = 1.0;
		if (postRainVisible) {
			// Post-rain shine control:
			// - 0..2.5 reduces post-rain puddle reflection intensity.
			// - 2.5 is neutral/current intensity.
			// - 2.5..5 increases intensity.
			// This controls direct/gloss puddle sheen; cubemap reflection strength is
			// driven by Post-Rain Water Clarity and scaled by this intensity control.
			float postRainShineControl = clamp(postRainPuddleWaterStrength, 0.0, 5.0);
			const float postRainShineNeutral = 2.5;
			float postRainShineReduceT = saturate(postRainShineControl / postRainShineNeutral);
			float postRainShineBoostT = saturate((postRainShineControl - postRainShineNeutral) / max(1e-3, 5.0 - postRainShineNeutral));
			float postRainShineBoostMask = postRainShineControl > postRainShineNeutral ? 1.0 : 0.0;
			float postRainShineCubemapScale = lerp(
				lerp(0.06, 1.0, postRainShineReduceT),
				lerp(1.0, 3.20, postRainShineBoostT),
				postRainShineBoostMask);
			postRainDirectScale = lerp(
				lerp(0.06, 0.82, postRainShineReduceT),
				lerp(0.82, 1.15, postRainShineBoostT),
				postRainShineBoostMask);
			postRainGlossScale = lerp(
				lerp(0.60, 0.95, postRainShineReduceT),
				lerp(0.95, 1.28, postRainShineBoostT),
				postRainShineBoostMask);

			// Preserve clearer water appearance after rain by shaping mid-range puddle values upward.
			float postRainSpecularPower = lerp(1.0, 0.75, saturate(postRainBlend * postRainShineBoostT));
			wetPuddleSpecular = lerp(puddleSpecularBaseSaturated, saturate(pow(puddleSpecularBaseSaturated, postRainSpecularPower)), postRainBlend);
			wetPuddleSpecular = lerp(wetPuddleSpecular, wetPuddleSpecular * shoreFactor, input.WorldPosition.z < waterHeight);

			// Keep the post-rain cubemap override focused on clearly puddled areas.
			// Broad wet film should not jump to a near-mirror state the moment rain stops.
			postRainOverridePhase = postRainOverridePhaseCandidate;
			postRainSpecBoostCurve = smoothstep(0.0, 1.0, postRainSpecBoostFromClarity);
			postRainMirrorMix = 1.0 - postRainSpecBoostCurve;
			// Post-rain cubemap scaling now layers on top of the user's general Wet Reflection
			// setting instead of replacing it outright. Keep the modifier near 1.0 so the
			// global wet reflection scale remains the dominant control.
			float postRainClarityCubemapScale = lerp(1.15, 0.65, postRainSpecBoostCurve);
			postRainPuddleReflectionOverrideScale = clamp(postRainClarityCubemapScale * postRainShineCubemapScale, 0.25, 1.6);
		}

		wetnessGlossinessSpecular = max(wetPuddleSpecular, max(wetFilmSpecularNonPuddle, shoreWetnessSpecularNonPuddle));
		float wetFilmNonPuddleSpecular = max(wetFilmSpecularNonPuddle, shoreWetnessSpecularNonPuddle);
#		if defined(TERRAIN_VARIATION) && defined(LANDSCAPE)
		if (useTerrainVariation) {
			terrainWetIndirectNormalStability = 0.18 * smoothstep(0.03, 0.22, wetFilmNonPuddleSpecular) * (1.0 - deepPuddleMask);
		}
#		endif
		float wetFilmDominance = saturate(wetFilmNonPuddleSpecular / max(wetnessGlossinessSpecular, 1e-3));
		// Keep wet-film looking like clear wetness (env reflection / darker surface) rather
		// than milky white direct-light glare when puddle coverage is low.
		float wetFilmDirectScale = lerp(0.55, 0.78, inRainFilmSpecularBoostFromBalance);
		wetDirectSpecularScale = lerp(1.0, wetFilmDirectScale, wetFilmDominance * saturate(wetFilmFloorScale * 0.85));
		// Rain phase: keep puddles wet-looking but reduce bright/milky white shine.
		wetDirectSpecularScale *= lerp(1.0, 0.24, rainPuddlePhase);
		wetnessGlossinessSpecular *= lerp(1.0, 0.88, rainPuddlePhase);
		// Rain Reflection Balance compensation is applied to the thin wet film above.
		// Deep puddles keep their normal rain-time response.
		// Post-rain phase: constrain direct white highlight while preserving cubemap clarity.
		wetDirectSpecularScale *= lerp(1.0, postRainDirectScale, postRainOverridePhase);
		wetnessGlossinessSpecular *= lerp(1.0, postRainGlossScale, postRainOverridePhase);
		float postRainDirectMirrorScale = lerp(1.0, 0.82, postRainMirrorMix);
		wetDirectSpecularScale *= lerp(1.0, postRainDirectMirrorScale, postRainOverridePhase * 0.90);
		float postRainSpecBoostScale = lerp(1.0, 2.45, postRainSpecBoostCurve);
		wetnessGlossinessSpecular *= lerp(1.0, postRainSpecBoostScale, postRainOverridePhase);
		float postRainDirectSpecCompensation = lerp(1.0, 0.82, postRainSpecBoostCurve);
		wetDirectSpecularScale *= lerp(1.0, postRainDirectSpecCompensation, postRainOverridePhase * 0.75);
		wetnessGlossinessSpecular = saturate(wetnessGlossinessSpecular * lerp(1.0, 1.90, deepPuddleMask));

		// Update flatness and normal calculations
		float flatnessAmount = smoothstep(max(CS_WETNESS_SETTINGS.PuddleMaxAngle, 0.0), 1.0, minWetnessAngle);
		float puddleMinWetness = puddleWaterThreshold;
		float puddleFlatness = smoothstep(puddleMinWetness, 1.0, wetPuddleSpecular);
		float rainFilmFlatness = smoothstep(0.04, 0.22, wetFilmSpecularNonPuddle) * wetFilmInRainBlend * 0.16;
		float shoreFilmFlatness = shoreWetnessSpecularNonPuddle * 0.10;
		flatnessAmount *= max(puddleFlatness, max(rainFilmFlatness, shoreFilmFlatness));
		flatnessAmount = saturate(lerp(flatnessAmount, 1.0, deepPuddleMask * 0.92));

		wetnessNormal = normalize(lerp(wetnessNormal, float3(0, 0, 1), flatnessAmount));

		// Apply ripple normal effects
		float raindropRippleSlopeSqr = dot(raindropInfo.xy, raindropInfo.xy);
		raindropRippleMask = smoothstep(0.0025, 0.04, raindropRippleSlopeSqr);
		if (any(raindropInfo.xyz != float3(0, 0, 1))) {
			float3 rippleNormal = normalize(lerp(float3(0, 0, 1), raindropInfo.xyz, lerp(1.0, flatnessAmount, 0.8)));
			wetnessNormal = CS_REORIENT_NORMAL(rippleNormal, wetnessNormal);
		}

		if (preserveWetnessHighlights)
			rainFilmWeight = Wetterness::GetRainFilmWeight(wetFilmSpecularNonPuddle,
				max(wetPuddleSpecular, shoreWetnessSpecularNonPuddle), nonPuddleFilmMask);
		[branch] if (rainFilmWeight < 1.0)
		{
			// Suppress grazing-angle over-brightening: keep wet gloss from top-down views,
			// but reduce "milky white" highlights when viewed close to horizontal.
			float wetnessViewNdotV = saturate(abs(dot(wetnessNormal, viewDirection)));
			float wetHighlightMask = smoothstep(0.03, 0.18, wetFilmNonPuddleSpecular);
			float wetHighlightReduction = max(0.25, CS_WETNESS_SETTINGS.WetHighlightReduction);
			float highlightReductionT = saturate((wetHighlightReduction - 1.0) / 9.0);
			float highlightReductionCurve = (highlightReductionT * highlightReductionT) * wetHighlightMask;
			float highlightRelaxT = saturate((1.0 - wetHighlightReduction) / 0.75) * wetHighlightMask;
			float grazingMask = 1.0 - smoothstep(0.10, 0.60, wetnessViewNdotV);
			float grazingMinAttenuation = 0.45;
			grazingMinAttenuation = lerp(grazingMinAttenuation, 0.01, highlightReductionCurve);
			grazingMinAttenuation = lerp(grazingMinAttenuation, 0.80, highlightRelaxT);
			float wetnessGrazingAttenuation = saturate(lerp(1.0, grazingMinAttenuation, grazingMask));
			wetnessGrazingAttenuation = lerp(1.0, wetnessGrazingAttenuation, wetHighlightMask);
			wetnessGrazingAttenuation = lerp(wetnessGrazingAttenuation, 1.0, rainFilmWeight);
			wetnessGlossinessSpecular *= wetnessGrazingAttenuation;
			// Persistent shore wetness is a dry-weather damp film control. Keep it visible even
			// when the generic wet-film grazing suppression removes rain/puddle glare.
			wetnessGlossinessSpecular = max(wetnessGlossinessSpecular, shoreWetnessSpecularNonPuddle);
#		if defined(SKIN) || defined(HAIR)
			wetnessGlossinessSpecular = max(wetnessGlossinessSpecular, characterWetnessSpecular);
#		endif
			wetHighlightReflectanceScale = lerp(1.0, wetnessGrazingAttenuation, saturate(0.30 * wetHighlightMask + highlightReductionCurve));
			float wetHighlightViewDistance = abs(viewPosition.z);
			float farWhiteDistanceMask = smoothstep(2048.0, 8192.0, wetHighlightViewDistance);
			float farGrazingWhiteMask = saturate(grazingMask * farWhiteDistanceMask);
			float farWhiteSuppression = farGrazingWhiteMask * highlightReductionCurve * (1.0 - rainFilmWeight);
			wetDirectSpecularScale *= lerp(1.0, 0.18, farWhiteSuppression);
			wetHighlightReflectanceScale *= lerp(1.0, 0.65, farWhiteSuppression);
		}
		// Reflection phase shaping:
		// - During rain: suppress wet cubemap reflections on thin rain film / shoreline dampness.
		// - Deep puddles keep their normal cubemap response already during rain.
		// - After rain: puddle cubemap response is set through the post-rain reflection
		//   scale override path below.
		float rainWetSurfaceMask = smoothstep(0.03, 0.20, max(rainContactVisible * nonPuddleFilmMask, shoreWetnessSpecularNonPuddle));
		float rainReflectionBalanceCurve = inRainCubemapSuppressionFromBalance * inRainCubemapSuppressionFromBalance;
		float rainCubemapSuppressionStrength = lerp(0.03, 0.32, rainReflectionBalanceCurve);
		wetRainCubemapSuppression = saturate(wetFilmInRainBlend * rainWetSurfaceMask * rainCubemapSuppressionStrength);
		wetHighlightReflectanceScale *= (1.0 - wetRainCubemapSuppression);

		float wetRoughnessScale = lerp(0.97, 0.995, postRainOverridePhase * postRainSpecBoostCurve);
		waterRoughnessSpecular = 1.0 - wetnessGlossinessSpecular * wetRoughnessScale;
		wetnessLightingStrength = saturate(1.0 - waterRoughnessSpecular);
#		if !defined(SKIN) && !defined(HAIR)
		if (rainFilmWeight > 0.0) {
#			if !defined(SKINNED)
			// Skinned PBR materials can use generic techniques without SKIN or HAIR defines.
			rainFilmReflectionStrength = wetFilmSpecularNonPuddle * rainFilmWeight;
#				if defined(TRUE_PBR)
			rainFilmReflectionStrength *= (PBRFlags & PBR::Flags::HairMarschner) == 0 ? 1.0 : 0.0;
#				endif
#			endif
			waterRoughnessSpecular = lerp(waterRoughnessSpecular,
				Wetterness::GetRainFilmRoughness(surfaceRoughness, wetFilmFloorScale), rainFilmWeight);
			wetnessLightingStrength = lerp(wetnessLightingStrength, saturate(wetnessGlossinessSpecular), rainFilmWeight);
			filmHighlightReduction = Wetterness::GetRainFilmHighlightReduction(CS_WETNESS_SETTINGS.WetHighlightReduction,
				rainFilmWeight * saturate(wetFilmSpecularNonPuddle));
		}
#		endif
	}

	WetnessSurfaceState state = (WetnessSurfaceState)0;
	state.enabled = wetnessEnabled ? 1.0 : 0.0;
	state.lightingStrength = wetnessLightingStrength;
	state.filmHighlightReduction = filmHighlightReduction;
	state.rainFilmWeight = rainFilmWeight;
	state.rainFilmReflectionStrength = rainFilmReflectionStrength;
	state.normal = wetnessNormal;
	state.glossinessSpecular = wetnessGlossinessSpecular;
	state.highlightReflectanceScale = wetHighlightReflectanceScale;
	state.directSpecularScale = wetDirectSpecularScale;
	state.raindropRippleMask = raindropRippleMask;
	state.rainCubemapSuppression = wetRainCubemapSuppression;
	state.puddleSkyReflectionScale = wetPuddleSkyReflectionScale;
	state.terrainIndirectNormalStability = terrainWetIndirectNormalStability;
	state.rainDarkeningAbsorption = rainDarkeningAbsorption;
	state.shoreDarkeningAbsorption = shoreDarkeningAbsorption;
	state.shoreDarkeningMask = shoreWetnessDarkeningMask;
	state.surfaceDarkeningMask = wetSurfaceDarkeningMask;
	state.postRainBlend = postRainBlend;
	state.postRainOverridePhase = postRainOverridePhase;
	state.postRainPuddleReflectionOverrideScale = postRainPuddleReflectionOverrideScale;
	state.postRainCubemapGlareReductionFromClarity = postRainCubemapGlareReductionFromClarity;
	state.roughnessSpecular = waterRoughnessSpecular;
	return state;
}
#	endif

#	if defined(WETTERNESS) && (!(defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)) || defined(TREE_ANIM))
void ApplyWetnessDarkening(
	inout MaterialProperties material,
	inout float porosity,
	float3 viewPosition,
	float envMask,
	bool wetnessEnabled,
	float shoreWetnessDarkeningMask,
	float wetSurfaceDarkeningMask,
	float rainDarkeningAbsorption,
	float shoreDarkeningAbsorption)
{
	// Persistent dry shoreline darkening uses the same shore wetness/range mask
	// as legacy Wetness Effects, but remains available when rain runtime is dry.
	float shorePersistentDarkeningMask = shoreWetnessDarkeningMask;
	float shorePersistentDarkeningStrength = max(0.0, CS_WETNESS_SETTINGS.ShorePersistentDarkeningStrength);
	shorePersistentDarkeningStrength = (shorePersistentDarkeningStrength < 1e-5) ? 0.0 : shorePersistentDarkeningStrength;
	const bool shorePersistentDarkeningEnabled = shorePersistentDarkeningStrength > 1e-4 && shorePersistentDarkeningMask > 1e-4;
	[branch] if (wetnessEnabled || shorePersistentDarkeningEnabled)
	{
#		if defined(TRUE_PBR)
#			if !defined(LANDSCAPE)
		[branch] if ((PBRFlags & PBR::Flags::TwoLayer) != 0)
		{
			porosity = 0;
		}
		else
#			endif
		{
			porosity = lerp(porosity, 0.0, saturate(sqrt(material.Metallic)));
		}
#		elif defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX)
		porosity = lerp(porosity, 0.0, saturate(sqrt(envMask)));
#		endif
		float wetDarkeningStrength = max(0.0, CS_WETNESS_SETTINGS.WetDarkeningStrength);
		float lodSafeWetDarkeningFade = 1.0;
		float viewDistance = abs(viewPosition.z);
		lodSafeWetDarkeningFade = 1.0 - smoothstep(4096.0, 12288.0, viewDistance);
		wetDarkeningStrength *= lerp(0.65, 1.0, lodSafeWetDarkeningFade);
		float rainDrivenWetness = wetSurfaceDarkeningMask;
		float wetnessDarkeningAmount = porosity * rainDarkeningAbsorption * rainDrivenWetness * wetDarkeningStrength;
		float rainWetVisualMask = smoothstep(0.02, 0.08, rainDrivenWetness);
		float wetDarkeningBlend = saturate(0.8 * wetDarkeningStrength) * rainWetVisualMask;
		wetDarkeningBlend *= lerp(0.75, 1.0, lodSafeWetDarkeningFade);
		if (wetDarkeningBlend > 0.0 && (wetnessDarkeningAmount != 0.0 || any(material.BaseColor < 0.0))) {
			float3 wetDarkenedBaseColor = pow(abs(material.BaseColor), 1.0 + wetnessDarkeningAmount);
			material.BaseColor = lerp(material.BaseColor, wetDarkenedBaseColor, wetDarkeningBlend);
#		if defined(TRUE_PBR) && defined(SNOW_COVER) && defined(TREE_ANIM)
			Foliage::DarkenSnowSubstrate(material, wetnessDarkeningAmount, wetDarkeningBlend);
#		endif
		}
#		if !defined(SKIN) && !defined(HAIR)
		[branch] if (shorePersistentDarkeningEnabled)
		{
			float shoreDarkeningMask = shorePersistentDarkeningMask;
			float shoreDarkeningAmount = porosity * shoreDarkeningAbsorption * shoreDarkeningMask * shorePersistentDarkeningStrength;
			float shoreDarkeningBlend = saturate(0.5 * shorePersistentDarkeningStrength) * shoreDarkeningMask;
			shoreDarkeningBlend *= lerp(0.75, 1.0, lodSafeWetDarkeningFade);
			if (shoreDarkeningBlend > 0.0 && (shoreDarkeningAmount != 0.0 || any(material.BaseColor < 0.0))) {
				float3 shoreDarkenedBaseColor = pow(abs(material.BaseColor), 1.0 + shoreDarkeningAmount);
				material.BaseColor = lerp(material.BaseColor, shoreDarkenedBaseColor, shoreDarkeningBlend);
#			if defined(TRUE_PBR) && defined(SNOW_COVER) && defined(TREE_ANIM)
				Foliage::DarkenSnowSubstrate(material, shoreDarkeningAmount, shoreDarkeningBlend);
#			endif
			}
		}
#		endif
	}
}
#	endif

#	if defined(WETTERNESS) && defined(DEFERRED)
void ApplyWetnessDeferredOutput(
	inout IndirectLobeWeights indirectLobeWeights,
	inout MaterialProperties material,
	inout float3 screenSpaceNormal,
	float wetRainCubemapSuppression,
	float wetnessGlossinessSpecular,
	float3 wetnessReflectance,
	float waterRoughnessSpecular,
	float3 wetIndirectNormal,
	uint eyeIndex)
{
	// Match rain-time indirect cubemap suppression in the deferred output. Without
	// this, the flattened wet normal/low roughness can still make the base material
	// reflect temporal sky cubemaps even after the explicit Wetterness lobe is muted.
	float wetDeferredCubemapScale = 1.0 - saturate(wetRainCubemapSuppression);
	float wetDeferredBlend = saturate(wetnessGlossinessSpecular * wetDeferredCubemapScale);
	indirectLobeWeights.specular *= lerp(1.0, wetDeferredCubemapScale, saturate(wetnessGlossinessSpecular));
	indirectLobeWeights.specular += wetnessReflectance;
	// The single deferred reflection lobe follows the water film only when it is smoother.
	if (waterRoughnessSpecular < material.Roughness) {
		float3 wetScreenSpaceNormal = SafeNormalize3(FrameBuffer::WorldToView(wetIndirectNormal, false, eyeIndex), screenSpaceNormal);
		screenSpaceNormal = lerp(screenSpaceNormal, wetScreenSpaceNormal, wetDeferredBlend);
		material.Roughness = lerp(material.Roughness, waterRoughnessSpecular, wetDeferredBlend);
	}
}
#	endif

#	if defined(WETTERNESS)
struct WetnessDirectLightState
{
	float enabled;
	float3 normal;
	float roughness;
	float pointLightRoughness;
	float pointLightHighlightReduction;
	float detailWeight;
	WetnessDirectLightingParams params;
};

WetnessDirectLightState CreateWetnessDirectLightState(
	float3 wetnessNormal,
	float3 worldNormal,
#		if defined(TRUE_PBR)
	float3 coatWorldNormal,
#		endif
	float3 directViewDirection,
	float waterRoughnessSpecular,
	float wetnessStrength,
	float filmHighlightReduction,
	WetReflectionParams wetReflectionParams,
	float wetDirectSpecularScale,
	float raindropRippleMask,
	float pointLightDarkness,
	float vrWetnessDirectDetailWeight,
	bool vrWetnessDirectDetailEnabled)
{
	WetnessDirectLightState state = (WetnessDirectLightState)0;
	state.normal = wetnessNormal;
	state.roughness = waterRoughnessSpecular;
	state.pointLightRoughness = waterRoughnessSpecular;
	state.detailWeight = vrWetnessDirectDetailWeight;

	if (!vrWetnessDirectDetailEnabled) {
		return state;
	}

	if (wetnessStrength <= 0.0) {
		return state;
	}

	WetReflectionParams wetReflectionParamsDirect = wetReflectionParams;
	wetReflectionParamsDirect.effectiveScale *= wetDirectSpecularScale;
	if (!HasWetReflectionParams(wetReflectionParamsDirect)) {
		return state;
	}

	// The climate night weight preserves daytime shading even under dark weather.
	// At night, protection must persist as animated ripple slopes cross zero.
	const float darkRippleMask = saturate(raindropRippleMask * pointLightDarkness);
	state.pointLightHighlightReduction = saturate(CS_WETNESS_SETTINGS.NightFactor * pointLightDarkness);
	state.pointLightRoughness = Wetterness::GetPointLightRoughness(
		state.roughness, darkRippleMask, state.pointLightHighlightReduction);
	state.pointLightHighlightReduction = max(state.pointLightHighlightReduction, filmHighlightReduction);

	// Match the direct-lighting context normalization so the prepared wet params remain
	// identical when shared across the directional light and both point-light loops.
	float3 directViewDirFallback = SafeNormalizeLighting(worldNormal, float3(0.0, 0.0, 1.0));
#		if defined(TRUE_PBR)
	directViewDirFallback = SafeNormalizeLighting(coatWorldNormal, directViewDirFallback);
#		endif
	float3 directViewDir = SafeNormalizeLighting(directViewDirection, directViewDirFallback);
	state.params = CreateWetnessDirectLightingParams(wetnessNormal, directViewDir, wetnessStrength, wetReflectionParamsDirect);
	state.params.highlightReduction = filmHighlightReduction;
	state.enabled = 1.0;
	return state;
}

#		if defined(DYNAMIC_CUBEMAPS)
struct WetnessIndirectLightState
{
	float enabled;
	float3 normal;
	float roughness;
	float strength;
	WetReflectionParams reflectionParams;
	float reflectanceScale;
	float filmHighlightReduction;
};

WetnessIndirectLightState CreateWetnessIndirectLightState(
	float3 wetIndirectNormal,
	float waterRoughnessSpecular,
	float wetnessStrength,
	float filmHighlightReduction,
	float rainFilmReflectionStrength,
	WetReflectionParams wetReflectionParams,
	float wetHighlightReflectanceScale,
	float wetPuddleSkyReflectionScale)
{
	WetnessIndirectLightState state = (WetnessIndirectLightState)0;
	state.normal = wetIndirectNormal;
	state.roughness = waterRoughnessSpecular;
	state.strength = wetnessStrength;
	state.filmHighlightReduction = filmHighlightReduction;
	state.reflectionParams = wetReflectionParams;
	state.reflectanceScale = wetHighlightReflectanceScale * wetPuddleSkyReflectionScale;

	if (state.strength <= 0.0) {
		return state;
	}

	if (!HasWetReflectionParams(wetReflectionParams)) {
		return state;
	}

	// Keep the enabled predicate aligned with the previous indirect path. Puddle sky scale
	// only affects the reflected cubemap intensity; the wet lobe rebalance still applies.
	if (wetHighlightReflectanceScale <= 1e-4) {
		return state;
	}

	state.reflectionParams.effectiveScale *= Wetterness::GetRainFilmReflectionScale(wetnessStrength, rainFilmReflectionStrength);
	state.enabled = 1.0;
	return state;
}
#		endif

struct WetnessLightingState
{
#		if defined(DYNAMIC_CUBEMAPS)
	WetnessIndirectLightState indirectLightState;
#		endif
	WetnessDirectLightState directLightState;
};

WetnessLightingState CreateWetnessLightingState(
	bool wetLightingVisible,
	float3 wetnessNormal,
	float3 worldNormal,
#		if defined(TRUE_PBR)
	float3 coatWorldNormal,
#		endif
	float3 directViewDirection,
	float waterRoughnessSpecular,
	float wetnessStrength,
	float filmHighlightReduction,
	float wetDirectSpecularScale,
	float raindropRippleMask,
	float pointLightDarkness,
#		if defined(DYNAMIC_CUBEMAPS)
	float3 wetIndirectNormal,
	float rainFilmReflectionStrength,
	float wetHighlightReflectanceScale,
	float wetPuddleSkyReflectionScale,
#		endif
	float postRainOverridePhase,
	float postRainPuddleReflectionOverrideScale,
	float vrWetnessDirectDetailWeight,
	bool vrWetnessDirectDetailEnabled)
{
	WetnessLightingState state;
#		if defined(DYNAMIC_CUBEMAPS)
	state.indirectLightState = (WetnessIndirectLightState)0;
#		endif
	state.directLightState = (WetnessDirectLightState)0;

	[branch] if (wetLightingVisible)
	{
		WetReflectionParams wetReflectionParams = CreateWetReflectionParams(CS_WETNESS_SETTINGS.WetIndirectSpecularScale);
		if (postRainOverridePhase > 1e-4) {
			// Post-rain puddles keep the general Wet Reflection scale as the baseline.
			// The post-rain controls only bias that baseline up or down.
			wetReflectionParams.effectiveScale = lerp(
				wetReflectionParams.effectiveScale,
				wetReflectionParams.effectiveScale * postRainPuddleReflectionOverrideScale,
				postRainOverridePhase);
		}

#		if defined(DYNAMIC_CUBEMAPS)
		state.indirectLightState = CreateWetnessIndirectLightState(
			wetIndirectNormal,
			waterRoughnessSpecular,
			wetnessStrength,
			filmHighlightReduction,
			rainFilmReflectionStrength,
			wetReflectionParams,
			wetHighlightReflectanceScale,
			wetPuddleSkyReflectionScale);
#		endif
		state.directLightState = CreateWetnessDirectLightState(
			wetnessNormal,
			worldNormal,
#		if defined(TRUE_PBR)
			coatWorldNormal,
#		endif
			directViewDirection,
			waterRoughnessSpecular,
			wetnessStrength,
			filmHighlightReduction,
			wetReflectionParams,
			wetDirectSpecularScale,
			raindropRippleMask,
			pointLightDarkness,
			vrWetnessDirectDetailWeight,
			vrWetnessDirectDetailEnabled);
	}
	return state;
}

#		if defined(DYNAMIC_CUBEMAPS)
float3 GetWetnessIndirectReflectance(
	inout IndirectLobeWeights indirectLobeWeights,
	IndirectContext indirectContext,
	WetnessIndirectLightState wetIndirectLightState)
{
	if (wetIndirectLightState.enabled <= 0.0) {
		return 0.0;
	}

	float3 wetnessReflectance = GetWetnessIndirectLobeWeights(
		indirectLobeWeights,
		wetIndirectLightState.normal,
		wetIndirectLightState.roughness,
		wetIndirectLightState.strength,
		indirectContext,
		wetIndirectLightState.reflectionParams);
	wetnessReflectance *= wetIndirectLightState.reflectanceScale;
	return Wetterness::CompressWetReflectance(wetnessReflectance, wetIndirectLightState.filmHighlightReduction);
}

#			if !defined(DEFERRED)
float3 ApplyWetnessCubemapClarity(float3 wetCubemapIrradiance, float postRainBlend, float postRainCubemapGlareReductionFromClarity)
{
	float wetCubemapClarityAmount = saturate(postRainBlend * postRainCubemapGlareReductionFromClarity);
	if (wetCubemapClarityAmount > 1e-4) {
		float wetCubemapClarityT = sqrt(smoothstep(0.0, 1.0, wetCubemapClarityAmount));
		float wetCubemapLuma = max(1e-4, dot(wetCubemapIrradiance, float3(0.2126, 0.7152, 0.0722)));
		float3 wetCubemapHue = wetCubemapIrradiance / wetCubemapLuma;
		float compressedLuma = wetCubemapLuma / (1.0 + wetCubemapClarityT * 1.8 * wetCubemapLuma);
		float3 glareReducedIrradiance = wetCubemapHue * compressedLuma;
		glareReducedIrradiance *= lerp(1.0, 1.12, wetCubemapClarityT);
		wetCubemapIrradiance = lerp(wetCubemapIrradiance, glareReducedIrradiance, wetCubemapClarityT);
	}
	return wetCubemapIrradiance;
}

float3 GetWetnessCubemapContribution(
	float2 screenUV,
	float3 wetIndirectNormal,
	float3 vertexNormal,
	float3 viewDirection,
	float waterRoughnessSpecular,
	float3 wetnessReflectance,
	float postRainBlend,
	float postRainCubemapGlareReductionFromClarity
#				if defined(SKYLIGHTING)
	,
	sh2 skylightingSH,
	float skylightingFadeOut
#				endif
)
{
	// A single initialized return avoids broken early-return codegen in unoptimized forward shaders.
	float3 contribution = 0.0;
	[branch] if (any(wetnessReflectance > 0.0))
	{
		float3 wetCubemapSampleDirection = reflect(-viewDirection, wetIndirectNormal);
		float3 wetCubemapIrradiance = SanitizeFloat3(DynamicCubemaps::GetDynamicCubemapSpecularIrradianceBiased(
			screenUV,
			wetIndirectNormal,
			vertexNormal,
			viewDirection,
			waterRoughnessSpecular,
			wetCubemapSampleDirection
#				if defined(SKYLIGHTING)
			,
			skylightingSH,
			skylightingFadeOut
#				endif
			));
		wetCubemapIrradiance = ApplyWetnessCubemapClarity(wetCubemapIrradiance, postRainBlend, postRainCubemapGlareReductionFromClarity);
		contribution = wetnessReflectance * wetCubemapIrradiance;
	}
	return contribution;
}
#			endif
#		endif

void ApplyWetnessDirectLightingOutput(
	inout DirectLightingOutput lightingOutput,
	DirectContext lightContext,
	WetnessDirectLightState wetDirectLightState,
	bool isPointLight)
{
	if (wetDirectLightState.enabled <= 0.0) {
		return;
	}

	DirectLightingOutput baseLightingOutput = lightingOutput;
	float roughness = isPointLight ? wetDirectLightState.pointLightRoughness : wetDirectLightState.roughness;
	WetnessDirectLightingParams params = wetDirectLightState.params;
	params.highlightReduction = isPointLight ? wetDirectLightState.pointLightHighlightReduction : params.highlightReduction;
	EvaluateWetnessLighting(wetDirectLightState.normal, lightContext, roughness, params, lightingOutput);
	ApplyVRLightingAuxiliaryOutputWeight(lightingOutput, baseLightingOutput, wetDirectLightState.detailWeight);
}
#	elif defined(WETNESS_EFFECTS)
void ApplyWetnessDirectLightingOutput(
	inout DirectLightingOutput lightingOutput,
	float3 wetnessNormal,
	DirectContext lightContext,
	float wetRoughness,
	float detailWeight)
{
	DirectLightingOutput baseLightingOutput = lightingOutput;
	EvaluateWetnessLighting(wetnessNormal, lightContext, wetRoughness, lightingOutput);
	ApplyVRLightingAuxiliaryOutputWeight(lightingOutput, baseLightingOutput, detailWeight);
}
#	endif

#	if defined(FUR_SHELLS) && !defined(FUR_SHELLS_DEPTH)
#		define FUR_EARLY_DEPTH [earlydepthstencil]
#	else
#		define FUR_EARLY_DEPTH
#	endif
#	include "Common/LightingAlpha.hlsli"

FUR_EARLY_DEPTH
PS_OUTPUT main(PS_INPUT input, bool frontFace : SV_IsFrontFace)
{
	PS_OUTPUT psout;
	uint eyeIndex = Stereo::GetEyeIndexPS(input.Position, VPOSOffset);

	float3 viewPosition = mul(FrameBuffer::CameraView[eyeIndex], float4(input.WorldPosition.xyz, 1)).xyz;
	float3 viewDirection = -SafeNormalize3(input.WorldPosition.xyz, float3(0.0, 0.0, 1.0));

	float2 screenUV = FrameBuffer::ViewToUV(viewPosition, true, eyeIndex);
	float screenNoise = Random::InterleavedGradientNoise(Stereo::EyeStableNoiseCoord(input.Position.xy, SharedData::BufferDim.xy), SharedData::FrameCount);
#	if defined(VR)  // shader detail foveation
	float vrAuxDetailWeight = GetVRLightingAuxiliaryDetailWeight(screenUV, eyeIndex);
	bool vrAuxDetailEnabled = ShouldEvaluateVRFoveatedDetail(vrAuxDetailWeight);
#		if defined(WETTERNESS)
	float vrWetternessDynamicDetailWeight = GetVRWetternessDynamicDetailWeight(screenUV, eyeIndex);
	bool vrWetternessDynamicDetailEnabled = ShouldEvaluateVRFoveatedDetail(vrWetternessDynamicDetailWeight);
	float vrWetnessDirectDetailWeight = min(vrAuxDetailWeight, vrWetternessDynamicDetailWeight);
	bool vrWetnessDirectDetailEnabled = ShouldEvaluateVRFoveatedDetail(vrWetnessDirectDetailWeight);
#		endif
#	else  // !defined(VR)
	const float vrAuxDetailWeight = 1.0f;
	const bool vrAuxDetailEnabled = vrAuxDetailWeight > 0.0f;
#		if defined(WETTERNESS)
	const float vrWetternessDynamicDetailWeight = 1.0;
	const bool vrWetternessDynamicDetailEnabled = true;
	const float vrWetnessDirectDetailWeight = 1.0;
	const bool vrWetnessDirectDetailEnabled = true;
#		endif
#	endif  // defined(VR)

#	if defined(DEFERRED)
	const bool inWorld = true;
#	else
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);
#	endif
	const bool inReflection = Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection;

	float nearFactor = smoothstep(4096.0 * 2.5, 0.0, viewPosition.z);

#	if defined(SKINNED) || !defined(MODELSPACENORMALS)
	float3x3 tbn = float3x3(input.TBN0.xyz, input.TBN1.xyz, input.TBN2.xyz);

#		if !defined(TREE_ANIM) && !defined(LOD)
	// Fix incorrect vertex normals on double-sided meshes
#			if defined(FUR_SHELLS)
	if (!frontFace && input.FurShell <= 0.0)
#			else
	if (!frontFace)
#			endif
		tbn = lerp(tbn, -tbn, nearFactor);
#		endif

	float3x3 tbnTr = transpose(tbn);

	tbnTr[0] = SafeNormalize3(tbnTr[0], float3(1.0, 0.0, 0.0));
	tbnTr[1] = SafeNormalize3(tbnTr[1], float3(0.0, 1.0, 0.0));
	tbnTr[2] = SafeNormalize3(tbnTr[2], float3(0.0, 0.0, 1.0));

	tbn = transpose(tbnTr);

#	endif  // defined (SKINNED) || !defined (MODELSPACENORMALS)

#	if defined(LANDSCAPE) && defined(LANDSCAPE_SEAMS)
	LandscapeSeams::Load(input.WorldPosition.xy + FrameBuffer::CameraPosAdjust[eyeIndex].xy, input.LandBlendWeights1, input.LandBlendWeights2);
#	endif

#	if !defined(TRUE_PBR)
#		if defined(LANDSCAPE)
	float shininess = dot(input.LandBlendWeights1, LandscapeTexture1to4IsSpecPower) + input.LandBlendWeights2.x * LandscapeTexture5to6IsSpecPower.x + input.LandBlendWeights2.y * LandscapeTexture5to6IsSpecPower.y;
#			if defined(LANDSCAPE_SEAMS)
	shininess += dot(LandscapeSeams::ExtraWeights, LandscapeSeams::Data.SpecPower);
#			endif
#		else
	float shininess = Lighting::HasSpecular() ? SpecularColor.w : 0.0;
#		endif  // defined (LANDSCAPE)
#	endif

#	if defined(TERRAIN_BLENDING)
	float blendFactorTerrain = 0.0;
	[flatten] if (SharedData::terrainBlendingSettings.Enabled)
	{
		float depthSampled = TerrainBlending::TerrainBlendingMaskTexture[input.Position.xy].x;

		float depthSampledLinear = SharedData::GetScreenDepth(depthSampled);
		float depthPixelLinear = SharedData::GetScreenDepth(input.Position.z);

		float blendScale = max(SharedData::terrainBlendingSettings.BlendStrength, 0.001);
		blendFactorTerrain = saturate((depthSampledLinear - depthPixelLinear) / (10.0 * blendScale));

		if (input.Position.z == depthSampled)
			blendFactorTerrain = 1;
	}
#	endif

	float2 uv = input.TexCoord0.xy;
	float2 uvOriginal = uv;
	float2 uvOriginal_ddx = ddx(uvOriginal);
	float2 uvOriginal_ddy = ddy(uvOriginal);
#	if defined(EMAT) && defined(PROJECTED_UV)
	float3 projectedPositionDx = ddx(input.WorldPosition.xyz);
	float3 projectedPositionDy = ddy(input.WorldPosition.xyz);
#	endif

#	if defined(FUR_SHELLS)
	const float furMipScale = exp2(SharedData::MipBias);
	float4 furSample = FurShells::TexShell.SampleGrad(SampColorSampler, FurShells::GetClumpedUv(uv, input.FurShell, FurShells::Current.WetStrength), ddx(uv) * furMipScale, ddy(uv) * furMipScale);
	bool furRootCovered = FurShells::IsRootCovered(input.FurRoot, eyeIndex);
#		if defined(MODELSPACENORMALS)
	float3 furFacingNormal = cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz));
#		else
	float3 furFacingNormal = tbnTr[2];
#		endif
	float furFacing = abs(dot(furFacingNormal, viewDirection)) * rsqrt(max(dot(furFacingNormal, furFacingNormal), 1e-12));
	float furCoverage = FurShells::GetCoverage(FurShells::GetStrandAlpha(furSample), lerp(FurShells::RootThreshold, FurShells::TipThreshold, input.FurShell), uv) * FurShells::GetLayerWeight(input.FurShell);
	if (input.FurShell > 0.0 && (furRootCovered || furCoverage < screenNoise))
		discard;
#	endif

#	if defined(TERRAIN_VARIATION_MESH) || (defined(TERRAIN_VARIATION) && defined(LANDSCAPE))
	InitializeTerrainStochasticGradients(uvOriginal_ddx, uvOriginal_ddy);
#	endif

#	if !defined(LANDSCAPE) && (defined(TERRAIN_VARIATION_MESH) || defined(EMAT))
	StochasticOffsets meshOffset = (StochasticOffsets)0;
#		if defined(TERRAIN_VARIATION_MESH)
	const bool applyMeshTV = SharedData::terrainVariationSettings.enableMeshSupport != 0 &&
	                         (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::TVMeshVariation) != 0;
	[branch] if (applyMeshTV)
	{
		meshOffset = ComputeStochasticOffsetsMesh(uvOriginal);
	}
#		else
	const bool applyMeshTV = false;
#		endif
#	endif

#	if defined(EMAT)
	float4 terrainMaterial = 0;
#		if defined(TERRAIN_TESSELLATION) && defined(LANDSCAPE)
	terrainMaterial = input.TerrainMaterial;
#		endif
	const bool aggressiveTerrainMaterial = terrainMaterial.z > 1.0;
	const bool parallaxDepthEnabled = SharedData::extendedMaterialSettings.ParallaxStrength > 0.0 && !aggressiveTerrainMaterial;
	float parallaxShadowQualityBase = viewPosition.z < ExtendedMaterials::ParallaxCheapDistance ? ExtendedMaterials::ParallaxNearShadowQuality : ExtendedMaterials::ParallaxFarShadowQuality;
	float parallaxShadowQuality = parallaxDepthEnabled ? GetVRLightingAuxiliaryQuality(parallaxShadowQualityBase, vrAuxDetailWeight) : 0.0;
	float terrainDirectionalShadowQuality = parallaxShadowQuality;
#		define COMPUTE_TERRAIN_SHADOW_BASE(OUT_CONTEXT) ExtendedMaterials::ComputeTerrainParallaxShadowBaseHeight(input, uv, terrainShadowMipLevels, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset, OUT_CONTEXT)
#		define EVAL_TERRAIN_DIR_SHADOW(CONTEXT, DIR_TS) ExtendedMaterials::EvaluateTerrainDirectionalParallaxShadowMultiplier(input, uv, terrainShadowMipLevels, DIR_TS, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset, CONTEXT)
#		if defined(LANDSCAPE)
#			if defined(TRUE_PBR)
#				define LANDSCAPE_PARALLAX_ENABLED (SharedData::extendedMaterialSettings.EnableParallax)
#			else
#				define LANDSCAPE_PARALLAX_ENABLED                                 \
					(SharedData::extendedMaterialSettings.EnableTerrainParallax || \
						(SharedData::extendedMaterialSettings.EnableParallax && ((Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::THLandHasDisplacement) != 0)))
#			endif
#		endif
#	endif

#	if defined(LANDSCAPE)
#		if defined(TERRAIN_VARIATION)
	StochasticOffsets sharedOffset = ComputeStochasticOffsets(input.TexCoord0.zw);
#		elif defined(EMAT)
	StochasticOffsets sharedOffset = (StochasticOffsets)0;
#		endif
#		if defined(EMAT)
	float mipLevels[6];
	float terrainShadowMipLevels[6];
	ExtendedMaterials::TerrainParallaxShadowContext terrainShadowContext = (ExtendedMaterials::TerrainParallaxShadowContext)0;
	bool terrainShadowBasePrepared = false;
	float cachedDirectionalTerrainParallaxShadow = 1.0;
	bool hasCachedDirectionalTerrainParallaxShadow = false;
	bool hasCachedTerrainShadowBaseHeight = false;
	bool hasTerrainParallaxShadow = false;
#		endif
#	else
	float mipLevel = 0;
#	endif  // LANDSCAPE
	float sh0 = 0;
#	if defined(SNOW_COVER) && defined(EMAT)
	bool snowHeightSampled = false;
#	endif
	float pixelOffset = 0;

#	if defined(EMAT)
#		if defined(LANDSCAPE)
	DisplacementParams displacementParams[6];
	displacementParams[0].DisplacementScale = 1.f;
	displacementParams[0].DisplacementOffset = 0.f;
	displacementParams[0].HeightScale = 1;
	displacementParams[0].FlattenAmount = 0;
#		else
	DisplacementParams displacementParams;
	displacementParams.DisplacementScale = 1.f;
	displacementParams.DisplacementOffset = 0.f;
	displacementParams.HeightScale = 1;
	displacementParams.FlattenAmount = 0;
#		endif

#	endif

	float curvature = 0;
	float normalSmoothness = 0;

#	if !defined(MODELSPACENORMALS)
	float3 vertexNormal = tbnTr[2];
#		if defined(EMAT)

	if (SharedData::extendedMaterialSettings.EnableParallaxWarpingFix
#			if defined(LANDSCAPE)
		&& LANDSCAPE_PARALLAX_ENABLED && !aggressiveTerrainMaterial
#			endif
	) {
		float3 ndx = ddx(vertexNormal);
		float3 ndy = ddy(vertexNormal);
		float3 fdx = ddx(input.WorldPosition.xyz);
		float3 fdy = ddy(input.WorldPosition.xyz);
		float fragSize = rcp(length(max(abs(fdx), abs(fdy))));
		float normalDelta = length(max(abs(ndx), abs(ndy))) * fragSize;
		float3 flatWorldNormal = normalize(-cross(fdx, fdy));
		normalSmoothness = saturate(1.0 - dot(vertexNormal, flatWorldNormal));
#			if defined(LANDSCAPE)
		curvature = sqrt(normalDelta);
		displacementParams[0].HeightScale = saturate(1.0 - curvature);
		displacementParams[0].FlattenAmount = (normalSmoothness + curvature);
#			else
		// Objects: do not crush HeightScale (that flattens convex faces you are looking at).
		// Only add FlattenAmount past the facing hemisphere (grazing > facing) and only if bent.
		// Flat walls stay at bend ≈ 0. Flatten tracks UV stretch (÷ facing).
		curvature = normalDelta;
		float facing = saturate(dot(vertexNormal, viewDirection));
		float grazing = 1.0 - facing;
		float bend = saturate(normalSmoothness + curvature);
		float silhouette = saturate(grazing - facing);
		// Cap FlattenAmount: ÷facing tracks UV stretch but can explode at grazing (~14× at the 0.0625 floor).
		displacementParams.FlattenAmount = saturate(silhouette * bend * rcp(max(facing, 0.0625)));
#			endif
	}
#		endif
#	endif

	float3 entryNormal = 0;
	float3 entryNormalTS = 0;
	float eta = 1;
	float3 refractedViewDirection = viewDirection;
	float4 sampledCoatColor = PBRParams2;
	float3 complexSpecular = 1.0;  // Declare complexSpecular at a higher scope so it's available throughout the shader (NEEDED FOR STOCH. FIX)

#	if defined(EMAT)
#		if defined(PARALLAX) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
	if (SharedData::extendedMaterialSettings.EnableParallax && parallaxDepthEnabled) {
		mipLevel = ExtendedMaterials::GetMipLevel(uv, TexParallaxSampler);
		uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, viewDirection, tbnTr, screenNoise, TexParallaxSampler, SampParallaxSampler, 0, displacementParams, applyMeshTV, meshOffset, pixelOffset);
		if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
			sh0 = ExtendedMaterials::SampleMeshParallaxHeight(TexParallaxSampler, SampParallaxSampler, uv, mipLevel, 0, applyMeshTV, meshOffset);
#			if defined(SNOW_COVER)
			snowHeightSampled = true;
#			endif
		}
	}
#		endif  // defined(PARALLAX) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

	bool complexMaterial = false;
	bool complexMaterialParallax = false;
	float4 complexMaterialColor = 1.0;

#		if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float envMaskBase = 1.0;
	bool envMaskBaseSampled = false;
	if (SharedData::extendedMaterialSettings.EnableComplexMaterial) {
		const float kMaskEpsilon = (4.0 / 255.0);
		float4 envMaskSample;
		MESH_TV_DATA(envMaskSample, TexEnvMaskSampler, SampEnvMaskSampler, uv);
		float envMaskAlpha = envMaskSample.w;
		float4 mipSample = TexEnvMaskSampler.SampleLevel(SampEnvMaskSampler, uv, 15);
		float envMaskTest = mipSample.w;
		envMaskBase = envMaskSample.x;
		envMaskBaseSampled = true;

		complexMaterial = envMaskTest < (1.0 - kMaskEpsilon);

		const bool grayscaleMask = (abs(mipSample.x - mipSample.y) < kMaskEpsilon) &&
		                           (abs(mipSample.x - mipSample.z) < kMaskEpsilon) &&
		                           (abs(mipSample.y - mipSample.z) < kMaskEpsilon);
		const bool solidBlackHeightMask = all(mipSample.xyz < kMaskEpsilon) &&
		                                  mipSample.w > kMaskEpsilon &&
		                                  mipSample.w < (1.0 - kMaskEpsilon);

		// Preserve height-only masks while rejecting grayscale environment masks.
		if (grayscaleMask && !solidBlackHeightMask)
			complexMaterial = false;

		if (complexMaterial) {
			if (parallaxDepthEnabled && envMaskAlpha > kMaskEpsilon && envMaskAlpha < (1.0 - kMaskEpsilon)) {
				complexMaterialParallax = true;
				mipLevel = ExtendedMaterials::GetMipLevel(uv, TexEnvMaskSampler);
				uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, viewDirection, tbnTr, screenNoise, TexEnvMaskSampler, SampTerrainParallaxSampler, 3, displacementParams, applyMeshTV, meshOffset, pixelOffset);
				if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
					sh0 = ExtendedMaterials::SampleMeshParallaxHeight(TexEnvMaskSampler, SampEnvMaskSampler, uv, mipLevel, 3, applyMeshTV, meshOffset);
#			if defined(SNOW_COVER)
					snowHeightSampled = true;
#			endif
				}
				MESH_TV_DATA(complexMaterialColor, TexEnvMaskSampler, SampEnvMaskSampler, uv);
			} else {
				complexMaterialColor = envMaskSample;
			}
			envMaskBase = complexMaterialColor.x;
		}
	}
#		endif  // ENVMAP

#		if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	bool PBRParallax = false;
	float pbrParallaxShadowFade = 1.0;
	[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture0) != 0)
	{
		float4 sampledCoatProperties;
		MESH_TV_COLOR(sampledCoatProperties, TexRimSoftLightWorldMapOverlaySampler, SampRimSoftLightWorldMapOverlaySampler, uv);
		sampledCoatColor.rgb *= Color::Diffuse(sampledCoatProperties.rgb);
		sampledCoatColor.a *= sampledCoatProperties.a;
	}
#			if !defined(FACEGEN) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
	[branch] if (SharedData::extendedMaterialSettings.EnableParallax && (PBRFlags & PBR::Flags::HasDisplacement) != 0)
	{
		PBRParallax = parallaxDepthEnabled;
#				if defined(VR)
		// Size-based retention is applied per light; interlayer shadows retain full strength.
		pbrParallaxShadowFade = ExtendedMaterials::GetVRParallaxShadowFade(viewPosition.z, (PBRFlags & PBR::Flags::InterlayerParallax) != 0);
#				endif
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			displacementParams.HeightScale *= PBRParams1.y;
			displacementParams.DisplacementScale = 0.5;
			displacementParams.DisplacementOffset = -0.25;

			eta = lerp(1.0, (1 - sqrt(MultiLayerParallaxData.y)) / (1 + sqrt(MultiLayerParallaxData.y)), sampledCoatColor.w);
			[branch] if ((PBRFlags & PBR::Flags::CoatNormal) != 0)
			{
				float4 entryNormalSample;
				MESH_TV_NORMAL(entryNormalSample, TexBackLightSampler, SampBackLightSampler, uvOriginal);
				entryNormalTS = normalize(TransformNormal(entryNormalSample.xyz));
			}
			else
			{
				float4 entryNormalSample;
				MESH_TV_NORMAL(entryNormalSample, TexNormalSampler, SampNormalSampler, uvOriginal);
				entryNormalTS = normalize(TransformNormal(entryNormalSample.xyz));
			}
			entryNormal = normalize(mul(tbn, entryNormalTS));
			refractedViewDirection = -refract(-viewDirection, entryNormal, eta);
		}
		else
		{
			displacementParams.HeightScale *= PBRParams1.y;
		}
		if (parallaxDepthEnabled) {
			mipLevel = ExtendedMaterials::GetMipLevel(uv, TexParallaxSampler);
			uv = ExtendedMaterials::GetParallaxCoords(viewPosition.z, uv, mipLevel, refractedViewDirection, tbnTr, screenNoise, TexParallaxSampler, SampParallaxSampler, 0, displacementParams, applyMeshTV, meshOffset, pixelOffset);
			if (SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0) {
				sh0 = ExtendedMaterials::SampleMeshParallaxHeight(TexParallaxSampler, SampParallaxSampler, uv, mipLevel, 0, applyMeshTV, meshOffset);
#				if defined(SNOW_COVER)
				snowHeightSampled = true;
#				endif
			}
		}
	}
#			endif  // Tangent-space displacement
#		endif      // TRUE_PBR

#	elif defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float4 envMaskSample;
	MESH_TV_DATA(envMaskSample, TexEnvMaskSampler, SampEnvMaskSampler, uv);
	float envMaskBase = envMaskSample.x;
#	endif  // EMAT

#	if defined(SNOW)
	bool useSnowSpecular = true;
#	else
	bool useSnowSpecular = false;
#	endif  // SNOW

#	if defined(SPARKLE) || !defined(PROJECTED_UV)
	bool useSnowDecalSpecular = true;
#	else
	bool useSnowDecalSpecular = false;
#	endif  // defined(SPARKLE) || !defined(PROJECTED_UV)

	float2 diffuseUv = uv;

#	if defined(SPARKLE)
	diffuseUv = ProjectedUVParams2.yy * input.TexCoord0.zw;
#	endif  // SPARKLE

#	if defined(LANDSCAPE)
	// Normalise blend weights
	float totalWeight = input.LandBlendWeights1.x + input.LandBlendWeights1.y + input.LandBlendWeights1.z +
	                    input.LandBlendWeights1.w + input.LandBlendWeights2.x + input.LandBlendWeights2.y;
#		if defined(LANDSCAPE_SEAMS)
	totalWeight += dot(LandscapeSeams::ExtraWeights, 1.0);
	if (totalWeight > 0.0)
		LandscapeSeams::ExtraWeights /= totalWeight;
#		endif
	if (totalWeight > 0.0) {
		input.LandBlendWeights1 /= totalWeight;
		input.LandBlendWeights2.xy /= totalWeight;
	}
	float3 blendedRGB = 0;
	float blendedAlpha = 0;
	float3 blendedNormalRGB = 0;
	float blendedNormalAlpha = 0;

#		if defined(TRUE_PBR)
	float4 blendedRMAOS = 0;
#		endif

#		if defined(EMAT)
	if (LANDSCAPE_PARALLAX_ENABLED && !aggressiveTerrainMaterial) {
		float terrainMaxTexDim = 0.0;
		ExtendedMaterials::InitializeTerrainMipLevels(uv, mipLevels, terrainMaxTexDim);
		[unroll] for (uint terrainMipIndex = 0; terrainMipIndex < 6; terrainMipIndex++)
		{
			terrainShadowMipLevels[terrainMipIndex] = min(mipLevels[terrainMipIndex], ExtendedMaterials::TerrainParallaxShadowMaxMipLevel);
		}

		displacementParams[1] = displacementParams[0];
		displacementParams[2] = displacementParams[0];
		displacementParams[3] = displacementParams[0];
		displacementParams[4] = displacementParams[0];
		displacementParams[5] = displacementParams[0];
#			if defined(TRUE_PBR)
		displacementParams[0].HeightScale *= PBRParams1.y;
		displacementParams[1].HeightScale *= LandscapeTexture2PBRParams.y;
		displacementParams[2].HeightScale *= LandscapeTexture3PBRParams.y;
		displacementParams[3].HeightScale *= LandscapeTexture4PBRParams.y;
		displacementParams[4].HeightScale *= LandscapeTexture5PBRParams.y;
		displacementParams[5].HeightScale *= LandscapeTexture6PBRParams.y;
#			endif

		float weights[6];
		weights[0] = weights[1] = weights[2] = weights[3] = weights[4] = weights[5] = 0.0;

		const bool terrainHeightBlending = SharedData::extendedMaterialSettings.EnableHeightBlending && !aggressiveTerrainMaterial;
		const bool geometryReplacesPom = terrainMaterial.z > 0.0 && terrainMaterial.y >= 0.9999;
		const bool doTerrainPom = parallaxDepthEnabled && !geometryReplacesPom &&
		                          ExtendedMaterials::TerrainHasAnyDisplacement() &&
		                          ExtendedMaterials::TerrainMaxWeightedHeightScale(input, displacementParams) > 0.01;
		[branch] if (doTerrainPom)
		{
			uv = ExtendedMaterials::GetParallaxCoords(input, viewPosition.z, uv, mipLevels, terrainMaxTexDim, viewDirection, tbnTr, screenNoise, displacementParams, sharedOffset, pixelOffset, weights, terrainMaterial.x);
		}
		else if (terrainHeightBlending)
		{
			float unusedHeight = ExtendedMaterials::GetTerrainHeight(screenNoise, input, uv, mipLevels, displacementParams, 1.0, input.LandBlendWeights1, input.LandBlendWeights2.xy, sharedOffset, weights);
		}

		if (terrainHeightBlending) {
			input.LandBlendWeights1.x = weights[0];
			input.LandBlendWeights1.y = weights[1];
			input.LandBlendWeights1.z = weights[2];
			input.LandBlendWeights1.w = weights[3];
			input.LandBlendWeights2.x = weights[4];
			input.LandBlendWeights2.y = weights[5];
#			if defined(LANDSCAPE_SEAMS)
			// Borrowed materials retain their share while height blending normalizes the engine layers.
			const float engineWeight = dot(input.LandBlendWeights1, 1.0) + input.LandBlendWeights2.x + input.LandBlendWeights2.y;
			if (engineWeight > 0.0) {
				const float engineScale = saturate(1.0 - dot(LandscapeSeams::ExtraWeights, 1.0)) / engineWeight;
				input.LandBlendWeights1 *= engineScale;
				input.LandBlendWeights2.xy *= engineScale;
			}
#			endif
		}
		hasTerrainParallaxShadow =
			parallaxDepthEnabled &&
			viewPosition.z < ExtendedMaterials::ParallaxCheapDistance &&
			ExtendedMaterials::TerrainHasAnyDisplacement() &&
			ExtendedMaterials::TerrainMaxWeightedHeightScale(input, displacementParams) > 0.01;
		if (!SharedData::extendedMaterialSettings.EnableTerrainShadowFix &&
			(doTerrainPom || hasTerrainParallaxShadow) && SharedData::extendedMaterialSettings.EnableShadows && terrainDirectionalShadowQuality > 0.0) {
			hasCachedTerrainShadowBaseHeight = COMPUTE_TERRAIN_SHADOW_BASE(terrainShadowContext);
			terrainShadowBasePrepared = true;
			if (doTerrainPom && hasCachedTerrainShadowBaseHeight) {
				float3 dirLightDirectionTS = mul(DirLightDirection, tbn).xyz;
				cachedDirectionalTerrainParallaxShadow = EVAL_TERRAIN_DIR_SHADOW(terrainShadowContext, dirLightDirectionTS);
				hasCachedDirectionalTerrainParallaxShadow = true;
			}
		}
	}
#		endif  // EMAT
#	endif      // LANDSCAPE

#	if defined(SPARKLE)
	diffuseUv = ProjectedUVParams2.yy * (input.TexCoord0.zw + (uv - uvOriginal));
#	else
	diffuseUv = uv;
#	endif  // SPARKLE

	float4 baseColor = 0;
	float4 normal = 0;
	float glossiness = 0;

	float4 rawRMAOS = 0;

	float4 glintParameters = 0;

#	if defined(SNOW)
#		if !defined(TRUE_PBR)
	float landSnowMask = 0.0;
#			if defined(LANDSCAPE)
	landSnowMask = GetLandSnowMaskValue(baseColor.w);
#			endif
#		endif
#	endif

#	if defined(LANDSCAPE)
#		if defined(TERRAIN_VARIATION)
#			define SampleTerrainColor(TEX, SAMP, UV, OFFSET) StochasticEffect(TEX, SAMP, UV, OFFSET, true)
#			define SampleTerrainNormal(TEX, SAMP, UV, OFFSET) StochasticEffectNormal(TEX, SAMP, UV, OFFSET, true)
#			define SampleTerrainMaterialData(TEX, SAMP, UV, OFFSET) StochasticEffectMaterialData(TEX, SAMP, UV, OFFSET, true)
#		else
#			define SampleTerrainColor(TEX, SAMP, UV, OFFSET) TEX.SampleBias(SAMP, UV, SharedData::MipBias)
#			define SampleTerrainNormal(TEX, SAMP, UV, OFFSET) TEX.SampleBias(SAMP, UV, SharedData::MipBias)
#			define SampleTerrainMaterialData(TEX, SAMP, UV, OFFSET) TEX.SampleBias(SAMP, UV, SharedData::MipBias)
#		endif
#		if defined(TRUE_PBR)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(0, TexColorSampler, SampColorSampler, TexNormalSampler, SampNormalSampler, TexRMAOSSampler, SampRMAOSSampler, PBRParams1, LandscapeTexture1GlintParameters, input.LandBlendWeights1.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(1, TexLandColor2Sampler, SampLandColor2Sampler, TexLandNormal2Sampler, SampLandNormal2Sampler, TexLandRMAOS2Sampler, SampLandRMAOS2Sampler, LandscapeTexture2PBRParams, LandscapeTexture2GlintParameters, input.LandBlendWeights1.y)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(2, TexLandColor3Sampler, SampLandColor3Sampler, TexLandNormal3Sampler, SampLandNormal3Sampler, TexLandRMAOS3Sampler, SampLandRMAOS3Sampler, LandscapeTexture3PBRParams, LandscapeTexture3GlintParameters, input.LandBlendWeights1.z)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(3, TexLandColor4Sampler, SampLandColor4Sampler, TexLandNormal4Sampler, SampLandNormal4Sampler, TexLandRMAOS4Sampler, SampLandRMAOS4Sampler, LandscapeTexture4PBRParams, LandscapeTexture4GlintParameters, input.LandBlendWeights1.w)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(4, TexLandColor5Sampler, SampLandColor5Sampler, TexLandNormal5Sampler, SampLandNormal5Sampler, TexLandRMAOS5Sampler, SampLandRMAOS5Sampler, LandscapeTexture5PBRParams, LandscapeTexture5GlintParameters, input.LandBlendWeights2.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER_PBR(5, TexLandColor6Sampler, SampLandColor6Sampler, TexLandNormal6Sampler, SampLandNormal6Sampler, TexLandRMAOS6Sampler, SampLandRMAOS6Sampler, LandscapeTexture6PBRParams, LandscapeTexture6GlintParameters, input.LandBlendWeights2.y)
#		else
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(0, TexColorSampler, SampColorSampler, TexNormalSampler, SampNormalSampler, input.LandBlendWeights1.x, LandscapeTexture1to4IsSnow.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(1, TexLandColor2Sampler, SampLandColor2Sampler, TexLandNormal2Sampler, SampLandNormal2Sampler, input.LandBlendWeights1.y, LandscapeTexture1to4IsSnow.y)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(2, TexLandColor3Sampler, SampLandColor3Sampler, TexLandNormal3Sampler, SampLandNormal3Sampler, input.LandBlendWeights1.z, LandscapeTexture1to4IsSnow.z)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(3, TexLandColor4Sampler, SampLandColor4Sampler, TexLandNormal4Sampler, SampLandNormal4Sampler, input.LandBlendWeights1.w, LandscapeTexture1to4IsSnow.w)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(4, TexLandColor5Sampler, SampLandColor5Sampler, TexLandNormal5Sampler, SampLandNormal5Sampler, input.LandBlendWeights2.x, LandscapeTexture5to6IsSnow.x)
	LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(5, TexLandColor6Sampler, SampLandColor6Sampler, TexLandNormal6Sampler, SampLandNormal6Sampler, input.LandBlendWeights2.y, LandscapeTexture5to6IsSnow.y)
#		endif
#		if defined(LANDSCAPE_SEAMS)
	LANDSCAPE_SEAMS_BLEND_EXTRAS
#		endif
#		undef SampleTerrainColor
#		undef SampleTerrainNormal
#		undef SampleTerrainMaterialData

	float4 rawBaseColor = float4(blendedRGB, blendedAlpha);
	baseColor = float4(Color::Diffuse(blendedRGB), blendedAlpha);
	normal = float4(blendedNormalRGB, blendedNormalAlpha);
#		if defined(TRUE_PBR)
	rawRMAOS = blendedRMAOS;
#		endif
#	else  // Non-landscape code
	float4 rawBaseColor;
	MESH_TV_COLOR_BIAS(rawBaseColor, TexColorSampler, SampColorSampler, diffuseUv);
#		if defined(FUR_SHELLS)
	if (input.FurShell > 0.0)
		rawBaseColor.rgb = lerp(rawBaseColor.rgb, furSample.rgb, FurShells::ShellColor);
#		endif
	baseColor = float4(Color::Diffuse(rawBaseColor.rgb), rawBaseColor.a);
	float4 normalColor;
	MESH_TV_NORMAL_BIAS(normalColor, TexNormalSampler, SampNormalSampler, uv);
	normal = normalColor;
#		if defined(TRUE_PBR)
	MESH_TV_DATA_BIAS(rawRMAOS, TexRMAOSSampler, SampRMAOSSampler, diffuseUv);
	rawRMAOS *= float4(PBRParams1.x, 1, 1, PBRParams1.z);
	if ((PBRFlags & PBR::Flags::Glint) != 0) {
		glintParameters = MultiLayerParallaxData;
	}
#		endif
#	endif

#	if defined(LOD_BLENDING)
#		if defined(LODOBJECTS) || defined(LODOBJECTSHD)
	if (SharedData::IsLODBlendingEnabled())
		baseColor.xyz = Color::CategoryGamma(baseColor.xyz, SharedData::lodBlendingSettings.LODObjectGamma) * SharedData::lodBlendingSettings.LODObjectBrightness;
#		elif defined(LODLANDSCAPE)
#			if defined(TERRAIN_VARIATION)
	[branch] if (SharedData::terrainVariationSettings.enableLODTerrainTilingFix)
	{
		float4 lodStochasticColor = StochasticSampleLOD(screenNoise, TexColorSampler, SampColorSampler, uv);
		baseColor.xyz = Color::Diffuse(lodStochasticColor.rgb);
	}
#			endif
	if (SharedData::IsLODBlendingEnabled())
		baseColor.xyz = Color::CategoryGamma(baseColor.xyz, SharedData::lodBlendingSettings.LODTerrainGamma) * SharedData::lodBlendingSettings.LODTerrainBrightness;
#		endif
#	endif  // LOD_BLENDING

	float landSnowMask1 = GetLandSnowMaskValue(baseColor.w);

#	if defined(MODELSPACENORMALS)
#		if defined(LODLANDNOISE)
	normal.xyz = normal.xzy - 0.5.xxx;
	float lodLandNoiseParameter = GetLodLandBlendParameter(baseColor.xyz);
	float noise = TexLandLodNoiseSampler.Sample(SampLandLodNoiseSampler, uv * 3.0.xx).x;
	float lodLandNoiseMultiplier = GetLodLandBlendMultiplier(lodLandNoiseParameter, noise);
#			if defined(SNOW_COVER)
	if (!SnowCover::IsActive())
#			endif
		baseColor.xyz *= lodLandNoiseMultiplier;
	normal.xyz *= 2;
	normal.w = 1;
	glossiness = 0;
#		elif defined(LODLANDSCAPE)
	normal.xyz = 2.0.xxx * (-0.5.xxx + normal.xzy);
	normal.w = 1;
	glossiness = 0;
#		else
	normal.xyz = normal.xzy * 2.0.xxx + -1.0.xxx;
	normal.w = 1;
	float4 specularSample;
	MESH_TV_DATA(specularSample, TexSpecularSampler, SampSpecularSampler, uv);
	glossiness = specularSample.x;
#		endif  // LODLANDNOISE
#	elif (defined(SNOW) && defined(LANDSCAPE))
	normal.xyz = GetLandNormal(landSnowMask1, normal.xyz, uv, SampNormalSampler, TexNormalSampler);
	glossiness = normal.w;
#	else
	normal.xyz = TransformNormal(normal.xyz);
	glossiness = normal.w;
#	endif  // MODELSPACENORMALS

#	if defined(WORLD_MAP)
	normal.xyz = GetWorldMapNormal(input, normal.xyz, rawBaseColor.xyz);
#	endif  // WORLD_MAP

#	if defined(DETAIL_MAPS) && !defined(MODELSPACENORMALS) && !defined(LANDSCAPE) && !defined(FUR_SHELLS)
	float3 detailPosition = input.WorldPosition.xyz;
#		if defined(VR)
	// Both eyes use the head center so distance fading agrees across stereo views.
	detailPosition += FrameBuffer::CameraPosAdjust[eyeIndex].xyz -
	                  0.5 * (FrameBuffer::CameraPosAdjust[0].xyz + FrameBuffer::CameraPosAdjust[1].xyz);
#		endif
	DetailMaps::Detail detailSample = DetailMaps::GetDetail(uv, length(detailPosition));
	baseColor.xyz *= detailSample.Albedo;
	normal.xyz = DetailMaps::ApplyNormal(normal.xyz, detailSample);
#		if defined(TRUE_PBR)
	rawRMAOS.x = saturate(rawRMAOS.x + detailSample.Roughness);
#		else
	glossiness = saturate(glossiness * (1.0 - detailSample.Roughness));
#		endif
#	endif

#	if defined(LANDSCAPE)
#		if defined(SNOW) && !defined(TRUE_PBR)
	landSnowMask = LandscapeTexture1to4IsSnow.x * input.LandBlendWeights1.x;
#		endif  // SNOW
#	endif      // LANDSCAPE

#	if defined(EMAT_ENVMAP)
	complexMaterial = complexMaterial && complexMaterialColor.y > (4.0 / 255.0);
	shininess = lerp(shininess, shininess * complexMaterialColor.y, complexMaterial);
	if (complexMaterial) {
		complexSpecular = lerp(1.0, baseColor.xyz, complexMaterialColor.z);
		baseColor.xyz = lerp(baseColor.xyz, 0.0, complexMaterialColor.z);
	}
#	endif  // defined (EMAT) && defined(ENVMAP)

#	if defined(FACEGEN)
	if (!Color::UseLinearLightingColorAdjustments()) {
		baseColor.xyz = GetFacegenBaseColor(baseColor.xyz, uv);
	} else {
		baseColor.xyz = Color::SkyrimGammaToLinear(GetFacegenBaseColor(Color::LinearToSkyrimGamma(baseColor.xyz), uv));
	}
#	elif defined(FACEGEN_RGB_TINT)
	if (!Color::UseLinearLightingColorAdjustments()) {
		baseColor.xyz = GetFacegenRGBTintBaseColor(baseColor.xyz, uv);
	} else {
		baseColor.xyz = Color::SkyrimGammaToLinear(GetFacegenRGBTintBaseColor(Color::LinearToSkyrimGamma(baseColor.xyz), uv));
	}
#	endif  // FACEGEN

#	if defined(CS_SKIN_SHADING)
	const bool skinEnabled = Skin::IsEnabled();
	SharedData::SkinData skinData = SharedData::skinData;
	float4 skinExtra = 1;
	float4 skinWetnessNormal = float4(0.5, 0.5, 1, 1);
	float skinWetMask = 1;
	float skinThickness = 1;
	const bool hasSkinExtra = Skin::skinMaterialFlags.x > 0.5;
	const bool hasSkinWetness = Skin::skinMaterialFlags.y > 0.5;
	const float skinBodyTiling = Skin::skinMaterialFlags.z >= 2.0 ? 1.0 : skinData.skinDetailParams.y;
#		if defined(WETTERNESS) || defined(WETNESS_EFFECTS)
	const bool skinNeedsWetness = skinData.physicalParams.w > 0 && skinData.wetResponse > 0 &&
	                              (Skin::skinPerGeometry.x > 0 || Skin::skinPerGeometry.y > 0 || skinData.skinParams2.y > 0);
#		else
	const bool skinNeedsWetness = false;
#		endif
	[branch] if (skinEnabled)
	{
		baseColor.xyz *= skinData.skinParams2.w;
		if (hasSkinExtra)
			skinExtra = Skin::TexSkinExtra.Sample(SampColorSampler, uv);
		if (Skin::skinMaterialFlags.w > 0.5 && skinData.sssParams.w > 0 && skinData.sssParams.x > 0)
			skinThickness = 1 - saturate(Skin::TexSkinThickness.Sample(SampColorSampler, uv).x);
#		if defined(WETTERNESS) || defined(WETNESS_EFFECTS)
		if (hasSkinWetness && skinData.physicalParams.w > 0 && skinData.wetResponse > 0 && (skinNeedsWetness || CS_WETNESS_SETTINGS.EnableWetnessEffects != 0)) {
			skinWetnessNormal = Skin::TexSkinWetness.Sample(SampColorSampler, uv);
			// Opaque grayscale/red masks store wetness in red; packed normals use alpha.
			bool grayscale = Skin::skinMaterialFlags.y > 1.5 || (skinWetnessNormal.a >= 0.99 &&
																	(all(abs(skinWetnessNormal.rgb - skinWetnessNormal.rrr) < 1.0 / 255.0) || all(skinWetnessNormal.yz < 1.0 / 255.0)));
			skinWetMask = saturate(grayscale ? skinWetnessNormal.r : skinWetnessNormal.a);
			if (grayscale)
				skinWetnessNormal.xyz = float3(0.5, 0.5, 1);
		}
		skinWetMask *= skinData.wetResponse;
#		endif
	}
#	endif

#	if defined(CS_HAIR_SHADING)
	float3 hairTint = 0;

	if (SharedData::hairSpecularSettings.Enabled) {
		hairTint = lerp(1, Color::Diffuse(TintColor.xyz), Color::ColorToLinear(input.Color.y));
		baseColor.xyz *= hairTint;
		baseColor.xyz = Hair::Saturation(baseColor.xyz, SharedData::hairSpecularSettings.HairSaturation);
		baseColor.xyz *= SharedData::hairSpecularSettings.BaseColorMult;
		baseColor.xyz = SharedData::hairSpecularSettings.HairMode == 1 ? baseColor.xyz * baseColor.xyz : baseColor.xyz;  // To match color for Marschner
	}

	float3 sampledHairFlow = 0;
	bool useHairFlowMap = false;
	[branch] if (Lighting::HasBackLighting() && SharedData::hairSpecularSettings.Enabled)
	{
		uint2 hairFlowDimensions = uint2(0, 0);
		sampledHairFlow = float3(TexBackLightSampler.Sample(SampBackLightSampler, uv).xy, 0.5f);
		TexBackLightSampler.GetDimensions(hairFlowDimensions.x, hairFlowDimensions.y);
		useHairFlowMap = (sampledHairFlow.x > 0.0 || sampledHairFlow.y > 0.0) && hairFlowDimensions.x > 32 && hairFlowDimensions.y > 32;
		sampledHairFlow = useHairFlowMap ? sampledHairFlow * 2.0f - 1.0f : float3(0.5f, 0.5f, 0.5f);
	}
#	endif

#	if defined(LOD_LAND_BLEND)
	float4 lodLandColor;

#		if defined(TERRAIN_VARIATION)
	float2 blendColorUV = input.TexCoord0.zw;
	[branch] if (SharedData::terrainVariationSettings.enableLODTerrainTilingFix)
		lodLandColor = StochasticSampleLOD(screenNoise, TexLandLodBlend1Sampler, SampLandLodBlend1Sampler, blendColorUV);
	else lodLandColor = TexLandLodBlend1Sampler.SampleBias(SampLandLodBlend1Sampler, blendColorUV, SharedData::MipBias);
#		else
	lodLandColor = TexLandLodBlend1Sampler.Sample(SampLandLodBlend1Sampler, input.TexCoord0.zw);
#		endif

	lodLandColor.xyz = Color::ColorToLinear(lodLandColor.xyz) * Color::VanillaDiffuseColorMult();
#		if defined(LOD_BLENDING)
	if (SharedData::IsLODBlendingEnabled())
		lodLandColor.xyz = Color::CategoryGamma(lodLandColor.xyz, SharedData::lodBlendingSettings.LODTerrainGamma) * SharedData::lodBlendingSettings.LODTerrainBrightness;
#		endif  // LOD_BLENDING
	float lodBlendParameter = GetLodLandBlendParameter(lodLandColor.xyz);
	float lodBlendMask = TexLandLodBlend2Sampler.Sample(SampLandLodBlend2Sampler, 3.0.xx * input.TexCoord0.zw).x;
	float lodLandFadeFactor = GetLodLandBlendMultiplier(lodBlendParameter, lodBlendMask);
	float lodLandBlendFactor = LODTexParams.z * input.LandBlendWeights2.w;
	normal.xyz = lerp(normal.xyz, float3(0, 0, 1), lodLandBlendFactor);

#		if !defined(TRUE_PBR)
	baseColor.w = 0;
	baseColor = lerp(baseColor, lodLandColor * lodLandFadeFactor, lodLandBlendFactor);
	glossiness = lerp(glossiness, 0, lodLandBlendFactor);
#		endif
#	endif  // LOD_LAND_BLEND

#	if defined(EMAT) && defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	const bool alphaParallax = PBRParallax;
#	else
	const bool alphaParallax = false;
#	endif
#	if defined(DO_ALPHA_TEST) && !defined(SPARKLE) && !(defined(LANDSCAPE) && !defined(LOD_LAND_BLEND))
	float alpha = EvaluateMaterialAlpha(input, baseColor.w, uvOriginal, alphaParallax);
#	endif

#	if defined(SNOW) && !defined(TRUE_PBR)
	useSnowSpecular = landSnowMask != 0.0;
#	endif  // SNOW

#	if defined(FUR_SHELLS)
	if (input.FurShell > 0.0)
		baseColor.xyz *= FurShells::GetDarkening(input.FurShell, furFacing) * FurShells::GetWetDarkening(FurShells::Current.WetStrength);
	if (input.FurShell > 0.0 && FurShells::Current.TouchDebug > 0.0) {
		const float4 touchDebug = FurShells::GetTouchDebugColor(input.FurTouch);
		baseColor.xyz = lerp(baseColor.xyz, touchDebug.rgb, touchDebug.a);
	}
#	endif

	float4 backLightColor = 0.0;
	float4 rimSoftLightColor = 0.0;
#	if !defined(LANDSCAPE)
	[branch] if (Lighting::HasBackLighting())
	{
		MESH_TV_COLOR(backLightColor, TexBackLightSampler, SampBackLightSampler, uv);
#		if defined(CS_HAIR_SHADING)
		if (useHairFlowMap) {
			backLightColor = 0.0f;
		}
#		endif
	}
	[branch] if (Lighting::LoadRimSoftLighting())
	{
		MESH_TV_COLOR(rimSoftLightColor, TexRimSoftLightWorldMapOverlaySampler, SampRimSoftLightWorldMapOverlaySampler, uv);
	}
#	endif

	uint numLights = min(7, uint(NumLightNumShadowLight.x));
	uint numShadowLights = min(4, uint(NumLightNumShadowLight.y));

#	if defined(MODELSPACENORMALS) && !defined(SKINNED)
	float3 worldNormal = normal.xyz;
	float3x3 tbnTr = ReconstructTBN(input.WorldPosition.xyz, worldNormal, screenUV);
#	else
	float3 worldNormal = SafeNormalize3(mul(tbn, normal.xyz), float3(0.0, 0.0, 1.0));
#		if defined(TREE_ANIM) && !defined(VR)
#			if defined(SNOW_COVER)
#				define TREE_SNOW_COVERAGE_NORMAL
	// Snow coverage must not inherit the camera-facing lighting adjustment.
	float3 treeSnowCoverageNormal = worldNormal;
#			endif
	float3 viewNormal = SafeNormalize3(FrameBuffer::WorldToView(worldNormal, false, eyeIndex), float3(0.0, 0.0, 1.0));
	viewNormal = float3(viewNormal.xy, -abs(viewNormal.z));
	worldNormal = SafeNormalize3(FrameBuffer::ViewToWorld(viewNormal, false, eyeIndex), worldNormal);
#		elif defined(TREE_ANIM)
	// VR must keep tree normals eye/view independent. If foliage is too dark,
	// tune foliage SSS in world/light space instead, e.g. controlled -NdotL/abs(NdotL).
#		endif

#		if defined(SPARKLE)
	float3 projectedNormal = normalize(mul(tbn, float3(ProjectedUVParams2.xx * normal.xy, normal.z)));
#		endif  // SPARKLE
#	endif      // defined (MODELSPACENORMALS) && !defined (SKINNED)

	float2 baseShadowUV = 1.0.xx;
	float4 shadowColor = 1.0;
	if ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) && ((Permutation::PixelShaderDescriptor & Permutation::LightingFlags::ShadowDir) || inWorld) || numShadowLights > 0) {
		baseShadowUV = input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy;
		float2 adjustedShadowUV = baseShadowUV * VPOSOffset.xy + VPOSOffset.zw;
		float2 shadowUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(adjustedShadowUV);
		shadowColor = TexShadowMaskSampler.Sample(SampShadowMaskSampler, shadowUV);
	}

	float projectedMaterialWeight = 0;

	float projWeight = 0;

#	if defined(PROJECTED_UV)
	float3 projGradientPosition = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz;
	float3 projWorldPos = input.WorldPosition.xyz;
#		if defined(EMAT)
#			if defined(TRUE_PBR)
	// A refracted substrate hit lies below the coating's outer surface.
	[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) == 0)
#			endif
	{
		projWorldPos += ProjectedMaterial::GetParallaxPositionOffset(uv - uvOriginal,
			uvOriginal_ddx, uvOriginal_ddy, projectedPositionDx, projectedPositionDy);
	}
#		endif
	projWorldPos += FrameBuffer::CameraPosAdjust[eyeIndex].xyz;
#		if defined(EMAT)
	float3 triFaceNormal = normalize(-cross(projectedPositionDx, projectedPositionDy));
#		else
	float3 triFaceNormal = normalize(-cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
#		endif
	float3 triWeights = Triplanar::GetWeights(tbnTr[2], triFaceNormal);
	float triNoise = Triplanar::StableNoise(projWorldPos, ProjectedUVParams.z);
#		if defined(EMAT)
	float projNoise = Triplanar::Sample(TexCharacterLightProjNoiseSampler, SampCharacterLightProjNoiseSampler, projWorldPos, triWeights, ProjectedUVParams.z, projGradientPosition).x;
#		else
	float projNoise = Triplanar::Sample(TexCharacterLightProjNoiseSampler, SampCharacterLightProjNoiseSampler, projWorldPos, triWeights, ProjectedUVParams.z).x;
#		endif
	float3 texProj = normalize(input.TexProj);
#		if defined(TREE_ANIM) || defined(LODOBJECTSHD)
	float vertexAlpha = 1;
#		else
	float vertexAlpha = input.Color.w;
#		endif  // defined (TREE_ANIM) || defined (LODOBJECTSHD)
	projWeight = -ProjectedUVParams.x * projNoise + (dot(worldNormal.xyz, texProj) * vertexAlpha - ProjectedUVParams.w);
#		if defined(LODOBJECTSHD)
	projWeight += (-0.5 + input.Color.w) * 2.5;
#		endif  // LODOBJECTSHD
#		if defined(TREE_SNOW_COVERAGE_NORMAL)
	float treeSnowProjWeight = -ProjectedUVParams.x * projNoise + (dot(treeSnowCoverageNormal, texProj) * vertexAlpha - ProjectedUVParams.w);
#			if defined(LODOBJECTSHD)
	treeSnowProjWeight += (-0.5 + input.Color.w) * 2.5;
#			endif
#		endif
#		if defined(SPARKLE)
	if (projWeight < 0)
		discard;

	rawBaseColor = Triplanar::SampleStochasticBias(TexColorSampler, SampColorSampler, projWorldPos, triWeights, ProjectedUVParams2.y, SharedData::MipBias, triNoise, projGradientPosition);
	baseColor = float4(Color::Diffuse(rawBaseColor.rgb), rawBaseColor.a);
	worldNormal.xyz = projectedNormal;
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
	treeSnowCoverageNormal = worldNormal;
#			endif
#		elif !defined(FACEGEN) && !defined(MULTI_LAYER_PARALLAX) && !defined(PARALLAX) && !defined(SPARKLE)
	if (ProjectedUVParams3.w > 0.5) {
		float diffuseNormalScale = ProjectedUVParams3.x * ProjectedUVParams.z;
		float3 projNormal = Triplanar::OrientNormalForScale(TransformNormal(Triplanar::SampleStochastic(TexProjNormalSampler, SampProjNormalSampler, projWorldPos, triWeights, diffuseNormalScale, triNoise, projGradientPosition).xyz), diffuseNormalScale);
		float detailNormalScale = ProjectedUVParams3.y * ProjectedUVParams.z;
		float3 projDetailNormal = Triplanar::OrientNormalForScale(TransformNormal(Triplanar::SampleStochastic(TexProjDetail, SampProjDetailSampler, projWorldPos, triWeights, detailNormalScale, triNoise, projGradientPosition).xyz), detailNormalScale);
		float3 finalProjNormal = SafeNormalize3(projDetailNormal * float3(1, 1, projNormal.z) + float3(projNormal.xy, 0), float3(0, 0, 1));
		bool projectedTextureIsSRGB = (Permutation::ExtraFeatureDescriptor & Permutation::ExtraFeatureFlags::ProjectedTextureIsSRGB) != 0;
		float3 projBaseColor = Color::ProjectedTextureColor(Triplanar::SampleStochastic(TexProjDiffuseSampler, SampProjDiffuseSampler, projWorldPos, triWeights, diffuseNormalScale, triNoise, projGradientPosition).xyz, projectedTextureIsSRGB) * Color::ColorToLinear(ProjectedUVParams2.xyz);
		projectedMaterialWeight = smoothstep(0, 1, 5 * (0.1 + projWeight));
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
		const float treeSnowMaterialWeight = smoothstep(0, 1, 5 * (0.1 + treeSnowProjWeight));
#			endif
#			if defined(TRUE_PBR)
		projBaseColor = max(0, projBaseColor.xyz * MaterialObjectRGBScale.xyz);
		rawRMAOS.xyw = lerp(rawRMAOS.xyw, float3(ParallaxOccData.x, 0, ParallaxOccData.y), projectedMaterialWeight);
		float4 projectedGlintParameters = 0;
		if ((PBRFlags & PBR::Flags::ProjectedGlint) != 0) {
			projectedGlintParameters = SparkleParams;
		}
		glintParameters = lerp(glintParameters, projectedGlintParameters, projectedMaterialWeight);
#			else
		projBaseColor *= Color::VanillaDiffuseColorMult();
#			endif  // TRUE_PBR
#			if defined(LOD_BLENDING) && (defined(LODOBJECTS) || defined(LODOBJECTSHD))
		if (SharedData::IsLODBlendingEnabled())
			projBaseColor.xyz = Color::CategoryGamma(projBaseColor.xyz, SharedData::lodBlendingSettings.LODObjectSnowGamma) * SharedData::lodBlendingSettings.LODObjectSnowBrightness;
#			endif  // LOD_BLENDING
		if (projectedMaterialWeight > 0
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
			|| treeSnowMaterialWeight > 0
#			endif
		) {
			float3 projectedWorldNormal = SafeNormalize3(Triplanar::TransformStochasticNormal(finalProjNormal, tbnTr[2], triWeights, triNoise), tbnTr[2]);
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
			if (treeSnowMaterialWeight > 0)
				treeSnowCoverageNormal = SafeNormalize3(lerp(treeSnowCoverageNormal, projectedWorldNormal, treeSnowMaterialWeight), treeSnowCoverageNormal);
			if (projectedMaterialWeight > 0)
#			endif
				worldNormal = SafeNormalize3(lerp(worldNormal, projectedWorldNormal, projectedMaterialWeight), worldNormal);
		}
		baseColor.xyz = lerp(baseColor.xyz, projBaseColor, projectedMaterialWeight);

#			if defined(SNOW)
		useSnowDecalSpecular = true;
#			endif  // SNOW
	} else {
		if (projWeight > 0) {
			baseColor.xyz = Color::Diffuse(ProjectedUVParams2.xyz);
#			if defined(SNOW)
			useSnowDecalSpecular = true;
#			endif  // SNOW
		}
	}

	if (Lighting::HasSpecular())
		useSnowSpecular = useSnowDecalSpecular;
#		endif      // SPARKLE

#	endif  // SNOW

#	if defined(WORLD_MAP)
	baseColor.xyz = GetWorldMapBaseColor(rawBaseColor.xyz, baseColor.xyz, projWeight);
#	endif  // WORLD_MAP

#	if defined(LIGHT_LIMIT_FIX) && defined(DEFERRED)
	float contactShadowViewScale = 1.0;
#	endif
#	if defined(DEFERRED) && !defined(LANDSCAPE) && defined(TERRAIN_BLENDING_OBJECTS)
	[branch] if (SharedData::terrainBlendingSettings.Enabled && inWorld && !inReflection && !SharedData::InMapMenu
#		if defined(REVERSE_Z)
				 && FrameBuffer::IsReverseProjection(eyeIndex)
#		endif
	)
	{
		const float visibleRawDepth = SharedData::DepthTexture.Load(int3(input.Position.xy, 0)).x;
		const float buriedDepth = TerrainBlending::GetBuriedDepth(visibleRawDepth, viewPosition.z);
		[branch] if (buriedDepth > 0.0)
		{
			const float normalBlend = TerrainBlending::GetObjectNormalBlend(buriedDepth, SharedData::terrainBlendingSettings.BlendStrength);
			worldNormal = SafeNormalize3(lerp(worldNormal, float3(0, 0, 1), normalBlend), float3(0, 0, 1));
#		if defined(TREE_SNOW_COVERAGE_NORMAL)
			treeSnowCoverageNormal = SafeNormalize3(lerp(treeSnowCoverageNormal, float3(0, 0, 1), normalBlend), float3(0, 0, 1));
#		endif
#		if defined(LIGHT_LIMIT_FIX)
			const float surfaceDepth = viewPosition.z - buriedDepth;
			if (surfaceDepth > LightLimitFix::GetContactShadowMinSceneDepth())
				contactShadowViewScale = saturate(surfaceDepth / viewPosition.z);
#		endif
		}
	}
#	endif

#	if defined(FUR_SHELLS)
	if (input.FurShell > 0.0)
		worldNormal = normalize(worldNormal - viewDirection * (min(dot(worldNormal, viewDirection), 0.0) - 1e-3));
#	endif

#	if defined(MODELSPACENORMALS)
#		if defined(CS_SKIN_SHADING) && !defined(SKINNED)
	if (skinEnabled)
		worldNormal = SafeNormalize3(worldNormal, float3(0, 0, 1));
#		endif
	float3 vertexNormal = worldNormal;
#	endif

#	if defined(CS_SKIN_SHADING)
#		if (defined(WETTERNESS) || defined(WETNESS_EFFECTS))
	float3 skinWetNormal = worldNormal.xyz;
	float skinWetness = 0.0f;
#		endif
	[branch] if (skinEnabled && (skinData.skinDetailParams.w > 0 || skinNeedsWetness))
	{
#		if (defined(WETTERNESS) || defined(WETNESS_EFFECTS))
		float2 wetUV = uv * skinBodyTiling;
		float2 dynamicWet = Skin::GetWetness(input.WorldPosition.z + FrameBuffer::CameraPosAdjust[eyeIndex].z, worldNormal.xyz);
		skinWetness = skinNeedsWetness ? Skin::PerlinNoise(wetUV, skinData.wetParams.x, skinData.wetParams.y, skinData.wetParams.z, clamp(dynamicWet.x + dynamicWet.y + skinData.skinParams2.y, 0.f, 2.f)) * skinWetMask : 0;
		float3 heightWetNormal = Skin::NormalFromHeight(skinWetness, skinData.wetParams.w * 0.0005, uv);
#		endif
		float2 detailUV = uv * skinData.skinDetailParams.x * skinBodyTiling;
#		if defined(MODELSPACENORMALS)
		const float3x3 tbnTr = Skin::SurfaceBasis(input.WorldPosition.xyz, worldNormal, uv);
		const float3x3 tbn = transpose(tbnTr);
		const float3 tangentNormal = float3(0, 0, 1);
#		else
		const float3 tangentNormal = SafeNormalize3(normal.xyz, float3(0, 0, 1));
#		endif  // MODELSPACENORMALS
		float3 combinedTangentNormal = tangentNormal;
		if (skinData.skinDetailParams.w > 0.0f) {
			float3 detailNormal = Skin::TexSkinDetailNormal.SampleBias(Skin::DetailSampler, detailUV, SharedData::MipBias).rgb * 2.0f - 1.0f;
			bool normalOnly = (uint(Skin::skinMaterialFlags.z) & 1u) != 0;
			if (normalOnly)
				detailNormal.z = sqrt(saturate(1.0f - dot(detailNormal.xy, detailNormal.xy)));
			float detailMask = normalOnly ? 1.0f : saturate(Skin::TexSkinDetailNormal.SampleBias(Skin::DetailSampler, uv, SharedData::MipBias).a);
			float detailWeight = skinData.skinDetailParams.z * detailMask;
			if (detailWeight != 0.0f) {
				detailNormal = normalize(float3(detailNormal.xy * detailWeight, max(detailNormal.z, 1e-4f)));
				combinedTangentNormal = SafeNormalize3(NormalBlending::Reorient(tangentNormal, detailNormal), tangentNormal);
				worldNormal.xyz = SafeNormalize3(mul(tbn, combinedTangentNormal), worldNormal.xyz);
			}
		}
#		if (defined(WETTERNESS) || defined(WETNESS_EFFECTS))
		if (skinWetness > 0.0f) {
			float3 wetNormal = heightWetNormal;
			if (hasSkinWetness) {
				float3 wetMaskNormal = SafeNormalize3(skinWetnessNormal.xyz * 2.0 - 1.0, float3(0, 0, 1));
				wetNormal = NormalBlending::Reorient(wetMaskNormal, wetNormal);
			}
			if (skinData.skinParams2.y > 1.0f) {
				wetNormal = lerp(wetNormal, tangentNormal, saturate(skinData.skinParams2.y - 1.0f));
			}
			float3 combinedWetNormal = SafeNormalize3(NormalBlending::Reorient(combinedTangentNormal, wetNormal), combinedTangentNormal);
			skinWetNormal = SafeNormalize3(lerp(worldNormal.xyz, mul(tbn, combinedWetNormal), saturate(skinWetness)), worldNormal.xyz);
		}
#		endif
	}
#	endif  // CS_SKIN

	float3 screenSpaceNormal = SafeNormalize3(FrameBuffer::WorldToView(worldNormal, false, eyeIndex), float3(0.0, 0.0, 1.0));

#	if defined(CS_HAIR_SHADING)
	float3 Bitangent = normalize(float3(input.TBN0.y, input.TBN1.y, input.TBN2.y));
	float3 hairT = 0;
	hairT = useHairFlowMap ? normalize(mul(tbn, sampledHairFlow)) : Bitangent;
	hairT = Hair::ReorientTangent(hairT, worldNormal);

	if (SharedData::hairSpecularSettings.Enabled) {
		if (SharedData::hairSpecularSettings.EnableTangentShift && SharedData::hairSpecularSettings.HairMode != 1) {
			float3 shiftedNormal = Hair::ShiftWorldNormal(hairT, worldNormal, 0, uv);
			screenSpaceNormal = normalize(FrameBuffer::WorldToView(shiftedNormal, false, eyeIndex));
		}
	}
#	endif

	MaterialProperties material = (MaterialProperties)0;

	material.F0 = 0;
	material.Roughness = 1;

#	if defined(TRUE_PBR)
	material.Noise = screenNoise;

	material.Roughness = clamp(rawRMAOS.x, PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
	material.Metallic = saturate(rawRMAOS.y);
	material.AO = rawRMAOS.z;

	// Apply vertex color to base color so PBR metals use it
	float3 pbrVertexColor = input.Color.xyz;
#		if defined(LANDSCAPE)
	if (SharedData::ShouldDisableTerrainVertexColors())
		pbrVertexColor = 1;
#		endif
	pbrVertexColor = PBR::ApplyVertexAOStrength(Color::SrgbToLinear(pbrVertexColor), SharedData::truePBRSettings.VertexAOStrength);

	if (!Color::UseLinearLightingColorAdjustments()) {
		baseColor.xyz = Color::SrgbToLinear(baseColor.xyz) * pbrVertexColor;
		material.F0 = lerp(saturate(rawRMAOS.w), baseColor.xyz, material.Metallic);
		baseColor.xyz = Color::LinearToSrgb(baseColor.xyz);
	} else {
		baseColor.xyz *= pbrVertexColor;
		material.F0 = lerp(saturate(rawRMAOS.w), baseColor.xyz, material.Metallic);
	}

	material.GlintScreenSpaceScale = max(1, glintParameters.x);
#		if defined(SNOW_COVER_GLINT)
	material.GlintLogMicrofacetDensity = SnowCover::DisabledGlintDensity;
#		else
	material.GlintLogMicrofacetDensity = clamp(PBR::Constants::MaxGlintDensity - glintParameters.y, PBR::Constants::MinGlintDensity, PBR::Constants::MaxGlintDensity);
#		endif
	material.GlintMicrofacetRoughness = clamp(glintParameters.z, PBR::Constants::MinGlintRoughness, PBR::Constants::MaxGlintRoughness);
	material.GlintDensityRandomization = clamp(glintParameters.w, PBR::Constants::MinGlintDensityRandomization, PBR::Constants::MaxGlintDensityRandomization);

	baseColor.xyz *= 1 - material.Metallic;

	material.BaseColor = baseColor.xyz;

	float3 coatWorldNormal = worldNormal;

#		if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::Subsurface) != 0)
	{
		material.SubsurfaceColor = PBRParams2.xyz;
		material.Thickness = PBRParams2.w;
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture0) != 0)
		{
			float4 sampledSubsurfaceProperties;
			MESH_TV_COLOR(sampledSubsurfaceProperties, TexRimSoftLightWorldMapOverlaySampler, SampRimSoftLightWorldMapOverlaySampler, uv);

			// If LL is off, Diffuse returns sRGB
			material.SubsurfaceColor *= Color::Diffuse(sampledSubsurfaceProperties.xyz);

			if (!Color::UseLinearLightingColorAdjustments()) {
				material.SubsurfaceColor = Color::LinearToSrgb(
					Color::SrgbToLinear(material.SubsurfaceColor) * pbrVertexColor);
			} else {
				material.SubsurfaceColor *= pbrVertexColor;
			}

			material.Thickness *= sampledSubsurfaceProperties.w;
		}
		material.Thickness = lerp(material.Thickness, 1, projectedMaterialWeight);
	}
	else if ((PBRFlags & PBR::Flags::TwoLayer) != 0)
	{
		material.CoatColor = sampledCoatColor.xyz;
		material.CoatStrength = sampledCoatColor.w;
		material.CoatRoughness = MultiLayerParallaxData.x;
		material.CoatF0 = MultiLayerParallaxData.y;

		float2 coatUv = uv;
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			coatUv = uvOriginal;
		}
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture1) != 0)
		{
			float4 sampledCoatProperties;
			MESH_TV_NORMAL(sampledCoatProperties, TexBackLightSampler, SampBackLightSampler, coatUv);
			material.CoatRoughness *= sampledCoatProperties.w;
			[branch] if ((PBRFlags & PBR::Flags::CoatNormal) != 0)
			{
#			if defined(MODELSPACENORMALS) && !defined(SKINNED)
				const float3x3 coatTBN = transpose(ReconstructTBN(input.WorldPosition.xyz, worldNormal, coatUv));
#			else
				const float3x3 coatTBN = tbn;
#			endif
				coatWorldNormal = normalize(mul(coatTBN, TransformNormal(sampledCoatProperties.xyz)));
			}
		}
		material.CoatStrength = lerp(material.CoatStrength, 0, projectedMaterialWeight);
	}

	[branch] if ((PBRFlags & PBR::Flags::Fuzz) != 0)
	{
		material.FuzzColor = MultiLayerParallaxData.xyz;
		material.FuzzWeight = MultiLayerParallaxData.w;
		material.FuzzRoughness = MaterialObjectRGBScale.w;
#			if !defined(FACEGEN)
		[branch] if ((PBRFlags & PBR::Flags::HasFuzzRoughnessTexture) != 0)
		{
			float4 fuzzRoughness;
			MESH_TV_COLOR(fuzzRoughness, TexParallaxSampler, SampParallaxSampler, uv);
			material.FuzzRoughness = fuzzRoughness.g;
		}
#			endif
		[branch] if ((PBRFlags & PBR::Flags::HasFeatureTexture1) != 0)
		{
			float4 sampledFuzzProperties;
			MESH_TV_COLOR(sampledFuzzProperties, TexBackLightSampler, SampBackLightSampler, uv);
			material.FuzzColor *= Color::Diffuse(sampledFuzzProperties.xyz);
			material.FuzzWeight *= sampledFuzzProperties.w;
		}
		material.FuzzWeight = lerp(material.FuzzWeight, 0, projectedMaterialWeight);
	}
#		endif
#	else
	material.BaseColor = baseColor.xyz;
	const bool hasSpecular = Lighting::HasSpecular();
	material.Shininess = hasSpecular ? shininess : 0;
	material.Glossiness = hasSpecular ? glossiness : 0;
	material.SpecularColor = hasSpecular ? SpecularColor.xyz : 0;
	material.rimSoftLightColor = rimSoftLightColor.xyz;
	material.backLightColor = backLightColor.xyz;
#	endif  // TRUE_PBR

#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		material.Shininess = SharedData::hairSpecularSettings.HairGlossiness;
		material.F0 = Hair::HairF0();
		if (SharedData::hairSpecularSettings.HairMode == 1) {
			material.Roughness = 1;
		} else {
			material.Roughness = ShininessToRoughness(material.Shininess * 0.75);
		}
	}
#	endif

	bool dynamicCubemap = false;

#	if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	float envMask = EnvmapData.x * MaterialData.x;

	float viewNormalAngle = dot(worldNormal.xyz, viewDirection);
	float3 envSamplingPoint = (viewNormalAngle * 2) * worldNormal.xyz - viewDirection;

	if (envMask > 0.0) {
		if (EnvmapData.y) {
#		if defined(EMAT)
			if (!envMaskBaseSampled) {
				float4 envMaskSample;
				MESH_TV_DATA(envMaskSample, TexEnvMaskSampler, SampEnvMaskSampler, uv);
				envMaskBase = envMaskSample.x;
			}
#		endif
			envMask *= envMaskBase;
		} else {
			envMask *= glossiness;
		}
	}

	float3 envColor = 0.0;

	if (envMask > 0.0) {
#		if defined(DYNAMIC_CUBEMAPS)
		uint2 envSize;
		TexEnvSampler.GetDimensions(envSize.x, envSize.y);

#			if defined(EMAT)
		if (envSize.x == 1 && envSize.y == 1 || complexMaterial) {
#			else
		if (envSize.x == 1 && envSize.y == 1) {
#			endif
			dynamicCubemap = true;

#			if defined(EMAT)
			if (!complexMaterial)
#			endif
			{
				// Dynamic Cubemap Creator sets this value to black, if it is anything but black it is wrong
				float3 envColorTest = TexEnvSampler.SampleLevel(SampEnvSampler, float3(0.0, 1.0, 0.0), 15).xyz;
				dynamicCubemap = all(envColorTest == 0.0);
			}

#			if defined(CREATOR)
			if (SharedData::cubemapCreatorSettings.Enabled) {
				dynamicCubemap = true;
			}
#			endif

			if (dynamicCubemap) {
				float4 envColorBase = TexEnvSampler.SampleLevel(SampEnvSampler, float3(1.0, 0.0, 0.0), 15);

				if (envColorBase.a < 1.0) {
					material.F0 = Color::SkyrimGammaToLinear(envColorBase.rgb);
					material.Roughness = envColorBase.a;
				} else {
					material.F0 = 1.0;
					material.Roughness = 1.0 / max(SharedData::cubemapCreatorSettings.MaxMipLevel, 1.0);
				}

#			if defined(CREATOR)
				if (SharedData::cubemapCreatorSettings.Enabled) {
					material.F0 = SharedData::cubemapCreatorSettings.CubemapColor.rgb;
					material.Roughness = SharedData::cubemapCreatorSettings.CubemapColor.a;
				}
#			endif

#			if defined(EMAT)
				float complexMaterialRoughness = 1.0 - complexMaterialColor.y;
				material.Roughness = lerp(material.Roughness, complexMaterialRoughness, complexMaterial);
				material.F0 = lerp(material.F0, complexSpecular, complexMaterial);
#				if defined(DETAIL_MAPS) && !defined(MODELSPACENORMALS) && !defined(LANDSCAPE) && !defined(FUR_SHELLS)
				material.Roughness = saturate(material.Roughness + detailSample.Roughness * complexMaterial);
#				endif
#			endif
			}
		}
#		endif

		if (!dynamicCubemap) {
			float3 envColorBase = Color::SkyrimGammaToLinear(TexEnvSampler.Sample(SampEnvSampler, envSamplingPoint).xyz);
			envColor = envColorBase.xyz * envMask;
		}
	}

#	endif  // defined (ENVMAP) || defined (MULTI_LAYER_PARALLAX) || defined(EYE)

#	if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		const float extraRoughness = BRDF::F_Schlick(0.04f, saturate(dot(worldNormal.xyz, viewDirection))).x * skinData.fuzzParams.w;
		material.Roughness = saturate(skinData.skinParams.x - skinData.skinParams.z * material.Glossiness);
		material.RoughnessSecondary = skinData.skinParams.y;
		if (hasSkinExtra) {
			material.Roughness = skinExtra.x * skinData.physicalParams.x;
			material.RoughnessSecondary = skinExtra.x * skinData.physicalParams.y;
		}
		material.Roughness = clamp(material.Roughness + extraRoughness, 0.02f, 1.0f);
		material.RoughnessSecondary = clamp(material.RoughnessSecondary + extraRoughness, 0.02f, 1.0f);
		material.SecondarySpecIntensity = skinData.skinParams2.x;
		material.Thickness = skinThickness;
		material.F0 = hasSkinExtra ? 0.08f * skinExtra.w * skinData.physicalParams.z : skinData.skinParams2.zzz;
		material.AO = saturate(skinExtra.z);
		material.FuzzWeight = skinData.fuzzParams.x * skinExtra.y;
		material.FuzzRoughness = skinData.fuzzParams.y;
		material.FuzzColor = skinData.fuzzParams.zzz;
	}
#	endif  // CS_SKIN

	float porosity = 1.0;

#	if defined(SKYLIGHTING)
#		if defined(VR)
	float3 positionMSSkylight = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz;
#		else
	float3 positionMSSkylight = input.WorldPosition.xyz;
#		endif
#		if !defined(DEFERRED) && defined(DYNAMIC_CUBEMAPS)
	// Later snow and hair shading can change the normal; both probe heights must use the same bias.
	const float3 skylightingSampleNormal = worldNormal;
#		endif
#		if defined(SKYLIGHTING_SHADOW_VIS)
	float skylightingShadowVisibility = 1.0;
#		endif
#		if defined(DEFERRED)
#			if defined(SKYLIGHTING_SHADOW_VIS)
	Skylighting::ShadowedSample skylightingSample = Skylighting::SampleWithShadow(positionMSSkylight, worldNormal, Lighting::UseSkylightingShadowVisibility());
	sh2 skylightingSH = skylightingSample.Probe;
	skylightingShadowVisibility = skylightingSample.Visibility;
#			else
	sh2 skylightingSH = Skylighting::Sample(positionMSSkylight, worldNormal);
#			endif
#		else
#			if defined(SKYLIGHTING_SHADOW_VIS)
	sh2 skylightingSH = Skylighting::UNIT_SH;
	if (inWorld) {
		Skylighting::ShadowedSample skylightingSample = Skylighting::SampleWithShadow(positionMSSkylight, worldNormal, Lighting::UseSkylightingShadowVisibility());
		skylightingSH = skylightingSample.Probe;
		skylightingShadowVisibility = skylightingSample.Visibility;
	}
#			else
	sh2 skylightingSH = Skylighting::UNIT_SH;
	[branch] if (inWorld)
		skylightingSH = Skylighting::Sample(positionMSSkylight, worldNormal);
#			endif
#		endif

#	endif

	float4 waterData = SharedData::GetWaterData(input.WorldPosition.xyz, eyeIndex);
	float waterHeight = waterData.w;
	float2 snowMeltWetness = 0;

#	if defined(SNOW_COVER)
	bool snowActive = SnowCover::IsActive() && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowInactive);
	float snowFactor = 0;
	[branch] if (snowActive)
	{
#		if defined(SKYLIGHTING)
		float snowSkyVisibility = (inWorld || inReflection) ? SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1)) : 0;
		float snowOcclusion = smoothstep(0, SnowCover::SkyVisibilityThreshold, snowSkyVisibility);
#		else
		float snowSkyVisibility = inWorld || inReflection;
		float snowOcclusion = inWorld || inReflection;
#		endif

#		if !defined(TREE_ANIM)
		bool snowBillboard = false;
#		endif
#		if defined(DO_ALPHA_TEST) && !defined(TREE_ANIM)
		float3 snowCardNormal = normalize(cross(ddx(input.WorldPosition.xyz), ddy(input.WorldPosition.xyz)));
		if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowFoliage) {
			snowBillboard = abs(dot(snowCardNormal, vertexNormal)) < 0.5;
			[branch] if (SharedData::snowCoverSettings.EnableExpensiveFoliage)
			{
				uint width, height;
				TexColorSampler.GetDimensions(width, height);
				float hasAlpha = 1 - TexColorSampler.SampleLevel(SampColorSampler, uv, 6).a;
				if (snowBillboard || hasAlpha > 0.001)
					snowOcclusion *= 1 - TexColorSampler.Sample(SampColorSampler, uv - float2(0, 2.0 / max(height, 1u))).a;
			}
		}
#		endif

		float3 adjustedWorldPos = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz;

		if (snowActive
#		if !defined(TREE_ANIM)
			&& !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NoSnow)
#		endif
		) {
#		if defined(TRUE_PBR)
#			if defined(TREE_ANIM)
			float disp = 0;
#			elif defined(LANDSCAPE)
			float disp = sh0;  // GetTerrainHeight is already (raw - 0.5) * HeightScale
#			elif defined(EMAT)
		float disp = snowHeightSampled ? (sh0 - 0.5) * displacementParams.HeightScale : 0;
#			else
		float disp = 0;
#			endif
#		elif defined(LANDSCAPE) && defined(EMAT)
			float disp = sh0;  // GetTerrainHeight is already (raw - 0.5) * HeightScale
#		elif defined(EMAT) && !defined(TREE_ANIM)
			float disp = snowHeightSampled ? (sh0 - 0.5) : 0;
#		else
			float disp = 0;
#		endif
#		if defined(TREE_ANIM) || defined(DO_ALPHA_TEST)
			float snowEnvironment = SnowCover::GetEnvironmentalMultiplier(adjustedWorldPos);
#		endif
			float3 snowNormal = worldNormal;
#		if defined(TREE_ANIM)
			snowNormal = normalize(snowNormal + float3(0, 0, SnowCover::FoliageNormalBias));
			float3 treeSnowNormal = snowNormal;
#			if defined(TREE_SNOW_COVERAGE_NORMAL)
			snowNormal = SafeNormalize3(treeSnowCoverageNormal + float3(0, 0, SnowCover::FoliageNormalBias), treeSnowCoverageNormal);
#			endif
			if (SharedData::snowCoverSettings.AffectTreeTint && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NoFoliageTint))
				SnowCover::ApplyFoliageColor(material.BaseColor, snowEnvironment);
#		elif defined(DO_ALPHA_TEST)
			const bool snowLODTree = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowLODTree) != 0;
			float3 treeSnowNormal = snowNormal;
			if (snowLODTree) {
				treeSnowNormal = normalize(snowNormal + float3(0, 0, SnowCover::FoliageNormalBias));
				snowNormal = treeSnowNormal;
				if (SharedData::snowCoverSettings.AffectTreeTint)
					SnowCover::ApplyFoliageColor(material.BaseColor, snowEnvironment);
			}
#		endif
#		if defined(DO_ALPHA_TEST) && !defined(TREE_ANIM)
			if (snowBillboard)
				snowNormal = normalize(float3(snowCardNormal.xy, abs(snowCardNormal.z) + SnowCover::FoliageNormalBias));
#		endif
#		if defined(LODLANDSCAPE) || defined(LODLANDNOISE)
			snowNormal = normalize(lerp(snowNormal, float3(0, 0, 1), 0.5));
#		endif
			float snowViewDist = length(viewPosition.xyz);
			SnowCover::CoverageInputs footprint = (SnowCover::CoverageInputs)0;
			footprint.position = adjustedWorldPos;
			SnowCover::FireMeltSample fireMelt = (SnowCover::FireMeltSample)0;
#		if !defined(TREE_ANIM) && !defined(DO_ALPHA_TEST)
			float snowScale = SnowCover::GetSurfaceScale(snowNormal, snowOcclusion, snowViewDist);
			[branch] if (snowScale != 0)
			{
				float snowEnvironment = SnowCover::GetEnvironmentalMultiplier(adjustedWorldPos);
#		endif
				float rooftopLift = 0;
#		if !defined(LANDSCAPE) && !defined(LOD) && !defined(TREE_ANIM) && !defined(LODLANDSCAPE) && !defined(LODLANDNOISE)
				if (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::SnowRooftop)
					rooftopLift = SnowCover::GetRooftopLift(input.ModelPosition.z, snowSkyVisibility);
#		endif
#		if !defined(TREE_ANIM) && !defined(DO_ALPHA_TEST)
				footprint = SnowCover::GetSurfaceFootprintWithScale(snowNormal, disp,
					adjustedWorldPos, input.WorldPosition.z - waterHeight,
					snowViewDist, rooftopLift, snowEnvironment, snowScale);
#		else
			footprint = SnowCover::GetSurfaceFootprint(snowNormal, disp, adjustedWorldPos,
				snowOcclusion, input.WorldPosition.z - waterHeight, snowViewDist, rooftopLift, snowEnvironment);
#		endif
#		if defined(WETTERNESS) && !defined(SKIN) && !defined(HAIR) && !defined(SKINNED)
				[branch] if (SharedData::snowMeltSettings.enabled && CS_WETNESS_SETTINGS.EnableWetnessEffects && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::NoSnowMelt))
				{
					float dryRoughness = material.Roughness;
#			if !defined(TRUE_PBR)
					dryRoughness = 1.0 - saturate(material.Glossiness);
#			endif
					snowMeltWetness = Wetterness::GetSnowMeltWetness(footprint,
						Wetterness::GetSurfaceDryingWeights(saturate(material.BaseColor), dryRoughness), fireMelt);
				}
#		endif
#		if !defined(TREE_ANIM) && !defined(DO_ALPHA_TEST)
			}
#		endif
			// Implicit material sampling needs reconverged lanes and their original positions.
#		if defined(TRUE_PBR)
			snowFactor = SnowCover::ApplySnowPBR(material, snowNormal, disp, footprint, snowViewDist, uv - uvOriginal, fireMelt);
#		else
			snowFactor = SnowCover::ApplySnow(material, snowNormal, disp, footprint, snowViewDist, uv - uvOriginal, fireMelt);
#		endif
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
			float3 snowCoverageGradient = FrameBuffer::ViewToWorld(-float3(ddx_fine(snowFactor), ddy_fine(snowFactor), 0), false, eyeIndex);
#		endif
			if (snowFactor > 0) {
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
				worldNormal = normalize(lerp(worldNormal, snowNormal, snowFactor * SnowCover::NormalBlendStrength) + snowCoverageGradient);
#		elif defined(TREE_ANIM)
				worldNormal = normalize(lerp(worldNormal, treeSnowNormal, snowFactor * SnowCover::NormalBlendStrength));
#		else
				if (!snowBillboard) {
#			if defined(DO_ALPHA_TEST)
					float3 snowShadingNormal = snowLODTree ? treeSnowNormal : normalize(mul(tbn, snowNormal));
#			else
					float3 snowShadingNormal = normalize(mul(tbn, snowNormal));
#			endif
					worldNormal = normalize(lerp(worldNormal, snowShadingNormal, snowFactor * SnowCover::NormalBlendStrength));
				}
#		endif
			}
#		if defined(LOD_LAND_BLEND) && defined(TRUE_PBR)
			lodLandFadeFactor = snowFactor + (1 - snowFactor) * lodLandFadeFactor;
			lodLandColor.rgb = lerp(lodLandColor.rgb, material.BaseColor * Color::PBRLightingScale, snowFactor);
#		endif
		}
#		if defined(LODLANDNOISE)
		if (snowActive)
			material.BaseColor *= snowFactor + (1 - snowFactor) * lodLandNoiseMultiplier;
#		endif
	}
#	endif  // SNOW_COVER
	float waterRoughnessSpecular = 1;
#	if defined(CS_SKIN) && (defined(WETTERNESS) || defined(WETNESS_EFFECTS))
	float actorWetness = 0;
	[branch] if (SharedData::skinData.skinParams.w > 0 && SharedData::skinData.physicalParams.w > 0)
	{
		float2 dynamicWet = Skin::GetWetness(input.WorldPosition.z + FrameBuffer::CameraPosAdjust[eyeIndex].z, worldNormal);
		actorWetness = saturate(dynamicWet.x + dynamicWet.y);
#		if defined(CS_SKIN_SHADING)
		actorWetness = skinEnabled ? saturate(skinWetness) : 0;
#		elif defined(HAIR)
		actorWetness = saturate(dynamicWet.x + dynamicWet.y + SharedData::skinData.skinParams2.y);
#		elif defined(TRUE_PBR)
		actorWetness *= 1 - material.Metallic;
#		endif
	}
#	endif

#	if defined(WETTERNESS)
#		if !defined(SKIN) && !defined(HAIR)
	float3 wetnessSurfaceBaseColor = saturate(material.BaseColor);
	float wetnessSurfaceRoughness = material.Roughness;
#			if !defined(TRUE_PBR)
	wetnessSurfaceRoughness = 1.0 - saturate(material.Glossiness);
#			endif
#		endif
	WetnessSurfaceState wetnessSurface = CreateWetnessSurfaceState(
		input,
		worldNormal,
		vertexNormal,
		viewPosition,
		viewDirection,
		waterHeight,
		inWorld,
		eyeIndex,
#		if !defined(SKIN) && !defined(HAIR)
		wetnessSurfaceBaseColor,
		wetnessSurfaceRoughness,
#		endif
		vrWetternessDynamicDetailWeight,
		vrWetternessDynamicDetailEnabled
#		if defined(SKYLIGHTING)
		,
		skylightingSH
#		endif
#		if defined(TERRAIN_VARIATION) && defined(LANDSCAPE)
		,
		true
#		endif
		,
		snowMeltWetness);

#		if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		wetnessSurface.lightingStrength *= skinWetMask;
		wetnessSurface.glossinessSpecular *= skinWetMask;
		wetnessSurface.roughnessSpecular = lerp(1.0, wetnessSurface.roughnessSpecular, skinWetMask);
		wetnessSurface.normal = SafeNormalize3(lerp(worldNormal.xyz, wetnessSurface.normal, skinWetMask), worldNormal.xyz);
	}
#		endif
#		if defined(CS_SKIN)
	if (actorWetness > 0) {
		wetnessSurface.enabled = 1;
		wetnessSurface.lightingStrength = max(wetnessSurface.lightingStrength, actorWetness);
		wetnessSurface.glossinessSpecular = max(wetnessSurface.glossinessSpecular, actorWetness);
		wetnessSurface.roughnessSpecular = min(wetnessSurface.roughnessSpecular, max(0.05, 1 - actorWetness));
#			if defined(CS_SKIN_SHADING)
		wetnessSurface.normal = SafeNormalize3(NormalBlending::Reorient(wetnessSurface.normal, skinWetNormal, worldNormal.xyz), skinWetNormal);
#			endif
	}
#		endif
	float3 wetnessNormal = wetnessSurface.normal;
	float wetnessGlossinessSpecular = wetnessSurface.glossinessSpecular;
	float wetHighlightReflectanceScale = wetnessSurface.highlightReflectanceScale;
	float wetDirectSpecularScale = wetnessSurface.directSpecularScale;
	float wetRaindropRippleMask = wetnessSurface.raindropRippleMask;
	float wetRainCubemapSuppression = wetnessSurface.rainCubemapSuppression;
	float wetPuddleSkyReflectionScale = wetnessSurface.puddleSkyReflectionScale;
	float terrainWetIndirectNormalStability = wetnessSurface.terrainIndirectNormalStability;
	float rainDarkeningAbsorption = wetnessSurface.rainDarkeningAbsorption;
	float shoreDarkeningAbsorption = wetnessSurface.shoreDarkeningAbsorption;
	float shoreWetnessDarkeningMask = wetnessSurface.shoreDarkeningMask;
	float wetSurfaceDarkeningMask = wetnessSurface.surfaceDarkeningMask;
	float postRainBlend = wetnessSurface.postRainBlend;
	float postRainOverridePhase = wetnessSurface.postRainOverridePhase;
	float postRainPuddleReflectionOverrideScale = wetnessSurface.postRainPuddleReflectionOverrideScale;
	float postRainCubemapGlareReductionFromClarity = wetnessSurface.postRainCubemapGlareReductionFromClarity;
	waterRoughnessSpecular = wetnessSurface.roughnessSpecular;
	const bool wetnessEnabled = wetnessSurface.enabled > 0.0;
#	elif defined(WETNESS_EFFECTS)
	// Initialize wetness parameters
	float wetness = 0.0;
	float3 wetnessNormal = vertexNormal.xyz;

	// Calculate shore wetness factors
	float wetnessDistToWater = abs(input.WorldPosition.z - waterHeight);
	float shoreFactor = saturate(1.0 - (wetnessDistToWater / SharedData::wetnessEffectsSettings.ShoreRange));
	float shoreFactorAlbedo = (input.WorldPosition.z < waterHeight) ? 1.0 : shoreFactor;

	// Calculate wetness angle and occlusion
	float minWetnessValue = SharedData::wetnessEffectsSettings.MinRainWetness;
	float minWetnessAngle = saturate(max(minWetnessValue, vertexNormal.z));
#		if defined(SKYLIGHTING)
	float wetnessOcclusion = inWorld ? saturate(SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1))) : 0.0;
#		else
	float wetnessOcclusion = inWorld;
#		endif
	float flatnessAmount = smoothstep(SharedData::wetnessEffectsSettings.PuddleMaxAngle, 1.0, minWetnessAngle);
	// Calculate raindrop effects
	float4 raindropInfo = float4(0, 0, 1, 0);
	bool shouldCalculateRaindrops = (worldNormal.z > 0.0) &&
	                                (SharedData::wetnessEffectsSettings.Raining > 0.0) &&
	                                (SharedData::wetnessEffectsSettings.EnableRaindropFx) &&
	                                (wetnessOcclusion > 0.5);

	if (shouldCalculateRaindrops && CanEvaluateSurfaceRainDrops(input)) {
#		if defined(SKINNED)
		float3 ripplePosition = input.ModelPosition.xyz;
#		elif defined(DEFERRED)
		float3 ripplePosition = input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz;
#		else
		float3 ripplePosition = !FrameBuffer::FrameParams.y ? input.ModelPosition.xyz : input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz;
#		endif
		raindropInfo = CS_GET_RAIN_DROPS(ripplePosition, SharedData::wetnessEffectsSettings.Time, wetnessNormal, flatnessAmount);
	}

	// Calculate different wetness types
	float rainWetness = SharedData::wetnessEffectsSettings.Wetness * minWetnessAngle * SharedData::wetnessEffectsSettings.MaxRainWetness;
	rainWetness = max(rainWetness, raindropInfo.w);

#		if defined(SKIN) || defined(HAIR)
	rainWetness = SharedData::wetnessEffectsSettings.SkinWetness * SharedData::wetnessEffectsSettings.Wetness;
#		endif

	float shoreWetness = shoreFactor * SharedData::wetnessEffectsSettings.MaxShoreWetness;
	wetness = max(shoreWetness, rainWetness);

	// Calculate puddle effects
	float puddleWetness = SharedData::wetnessEffectsSettings.PuddleWetness * minWetnessAngle;
	float puddle = wetness;

#		if !defined(SKINNED) && !defined(SKIN)
	if (wetness > 0.0 || puddleWetness > 0.0) {
		float3 puddleCoords = ((input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz) * 0.5 + 0.5) * 0.01 / SharedData::wetnessEffectsSettings.PuddleRadius;
		puddle = Random::perlinNoise(puddleCoords) * 0.5 + 0.5;
		puddle = puddle * ((minWetnessAngle / SharedData::wetnessEffectsSettings.PuddleMaxAngle) * SharedData::wetnessEffectsSettings.MaxPuddleWetness * 0.25) + 0.5;
		puddle *= lerp(wetness, puddleWetness, saturate(puddle - 0.25));
	}
#		endif

	// Apply occlusion and distance factors
	puddle *= saturate(wetnessOcclusion * 2.0) * nearFactor;
	wetnessNormal = lerp(worldNormal.xyz, wetnessNormal, saturate(puddle));

	// Calculate wetness glossiness factors
	float wetnessGlossinessAlbedo = max(puddle, shoreFactorAlbedo * SharedData::wetnessEffectsSettings.MaxShoreWetness);
	wetnessGlossinessAlbedo *= wetnessGlossinessAlbedo;

	float wetnessGlossinessSpecular = puddle;
	if (input.WorldPosition.z < waterHeight) {
		wetnessGlossinessSpecular *= shoreFactor;
	}

	// Update flatness and normal calculations
	flatnessAmount *= smoothstep(SharedData::wetnessEffectsSettings.PuddleMinWetness, 1.0, wetnessGlossinessSpecular);

	// Ripple normals can remain active even when the splotch channel is zero.
	[branch] if (any(raindropInfo.xyz != float3(0, 0, 1)))
	{
		float3 rippleNormal = normalize(lerp(float3(0, 0, 1), raindropInfo.xyz, lerp(flatnessAmount, 1.0, 0.5)));
		wetnessNormal = CS_REORIENT_NORMAL(rippleNormal, wetnessNormal);
	}

	// Minimum roughness prevents an extreme retroreflective peak (NdotH→1) for near-zero
	// roughness puddles. Real water has ripples and surface tension that keep it from being
	// optically perfect; the ripple normal map adds micro-variation but GGX still peaks
	// sharply without this floor.
	static const float wetnessMinPuddleRoughness = 0.05;
#		if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		wetnessGlossinessAlbedo *= skinWetMask;
		wetnessGlossinessSpecular *= skinWetMask;
		wetnessNormal = SafeNormalize3(lerp(worldNormal.xyz, wetnessNormal, skinWetMask), worldNormal.xyz);
	}
#		endif
#		if defined(CS_SKIN)
	wetnessGlossinessSpecular = max(wetnessGlossinessSpecular, actorWetness);
#			if defined(CS_SKIN_SHADING)
	if (actorWetness > 0)
		wetnessNormal = SafeNormalize3(NormalBlending::Reorient(wetnessNormal, skinWetNormal, worldNormal.xyz), skinWetNormal);
#			endif
#		endif
	waterRoughnessSpecular = max(saturate(1.0 - wetnessGlossinessSpecular), wetnessMinPuddleRoughness);
#	endif

	float llDirLightMult = Color::UseLinearLightingColorAdjustments() && !SharedData::linearLightingSettings.isDirLightLinear && !SharedData::InInterior ? SharedData::linearLightingSettings.dirLightMult : 1.0f;
	float3 dirLightColor = Color::DirectionalLight(DirLightColor.xyz / max(llDirLightMult, 1e-5), SharedData::linearLightingSettings.isDirLightLinear) * llDirLightMult;
	float3 dirLightColorMultiplier = 1;

#	if defined(WATER_EFFECTS)
	if (inWorld || inReflection)
		dirLightColorMultiplier *= WaterEffects::ComputeCaustics(waterData, input.WorldPosition.xyz, eyeIndex);
#	endif

	float dirLightAngle = dot(worldNormal.xyz, DirLightDirection.xyz);
	const bool hasEngineDirectionalShadowMask = (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) && (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::ShadowDir);

	bool inDirShadow = hasEngineDirectionalShadowMask && shadowColor.x == 0 &&
	                   (Lighting::HasSoftLighting() || Lighting::HasBackLighting() || Lighting::HasRimLighting() || dirLightAngle > 0.0);

	float3 refractedDirLightDirection = DirLightDirection;
#	if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
	{
		if (dot(DirLightDirection, coatWorldNormal) > 0)
			refractedDirLightDirection = -refract(-DirLightDirection, coatWorldNormal, eta);
	}
#	endif

	float dirSoftShadow = 1.0;
	float dirVSMDetailedShadow = 1.0;

#	if defined(SKYLIGHTING_SHADOW_VIS)
	const bool useSkylightingShadow = Lighting::UseSkylightingShadowVisibility() && Skylighting::IsEnabled() && SharedData::skylightingSettings.ShadowDataAvailable != 0;
#	endif

#	if defined(VOLUMETRIC_SHADOWS)
	bool dirVSMShadowSampled = false;
	if (inWorld && !inReflection && ShadowSampling::HasDirectionalShadows()
#		if defined(DEFERRED) && defined(SKYLIGHTING_SHADOW_VIS)
		&& !useSkylightingShadow
#		endif
	) {
		dirSoftShadow = ShadowSampling::GetLightingShadow(input.WorldPosition.xyz, eyeIndex, dirVSMDetailedShadow);
		dirVSMShadowSampled = true;
	}
#	endif

	float dirDetailedShadow = 1.0;
	float parallaxShadow = 1;

	if (hasEngineDirectionalShadowMask) {
		dirDetailedShadow *= shadowColor.x;
#	if !defined(VOLUMETRIC_SHADOWS)
		dirSoftShadow = dirDetailedShadow;
#	else
		if (!SharedData::VolumetricShadowsEnabled)
			dirSoftShadow = dirDetailedShadow;
#	endif
	} else {
#	if !defined(DEFERRED)
		// Only forward passes may synthesize a missing detailed mask. Deferred LOD
		// permutations commonly have no engine mask and must keep direct lighting unshadowed.
#		if defined(VOLUMETRIC_SHADOWS)
		dirDetailedShadow = dirVSMDetailedShadow;
#		else
		if (!SharedData::InInterior && inWorld) {
			dirDetailedShadow *= ShadowSampling::GetLightingShadow(screenNoise, input.WorldPosition.xyz, eyeIndex);
			dirSoftShadow = dirDetailedShadow;
		}
#		endif
#	endif
	}

#	if defined(VOLUMETRIC_SHADOWS)
	if (!dirVSMShadowSampled)
		dirSoftShadow = dirDetailedShadow;
	// A default detailed value of 1.0 must not erase soft VSM on deferred no-mask draws.
	else if (hasEngineDirectionalShadowMask)
		dirSoftShadow = max(dirSoftShadow, dirDetailedShadow);
#	endif

#	if defined(SKYLIGHTING_SHADOW_VIS)
	// Probe visibility must respect map occlusion without inheriting contact shadows.
	const float dirMapShadow = dirDetailedShadow;
#	endif

#	if defined(SCREEN_SPACE_SHADOWS) && defined(DEFERRED)
	bool applyScreenSpaceShadow = dirLightAngle >= 0.0;
#		if defined(TREE_ANIM)
	applyScreenSpaceShadow = applyScreenSpaceShadow || SharedData::foliageLightingSettings.EnableFoliageScattering != 0;
#		endif
	if (!SharedData::InInterior && applyScreenSpaceShadow)
		dirDetailedShadow *= ScreenSpaceShadows::GetScreenSpaceShadow(input.Position.xyz, screenUV, screenNoise, eyeIndex);
#	endif

#	if defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
#		if defined(VR) && defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE) && !defined(FACEGEN) && !defined(PARALLAX) && !defined(EMAT_ENVMAP)
	float shadowDistanceFade = inWorld && SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0 && PBRParallax ? pbrParallaxShadowFade : 1.0;
	ExtendedMaterials::VRParallaxShadowContext pbrParallaxShadowContext = ExtendedMaterials::PrepareVRParallaxShadowContext(shadowDistanceFade, displacementParams, uvOriginal_ddx, uvOriginal_ddy);
#		endif
	[branch] if (inWorld && SharedData::extendedMaterialSettings.EnableShadows && parallaxShadowQuality > 0.0)
	{
#		if !defined(LANDSCAPE) && (defined(PARALLAX) || defined(EMAT_ENVMAP))
		float3 dirLightDirectionTS = mul(refractedDirLightDirection, tbn).xyz;
#		endif
#		if defined(LANDSCAPE)
		if (LANDSCAPE_PARALLAX_ENABLED && dirLightAngle > 0.0 && dirDetailedShadow > 0.0) {
			if (hasCachedDirectionalTerrainParallaxShadow) {
				dirDetailedShadow *= cachedDirectionalTerrainParallaxShadow;
			} else {
				if (!terrainShadowBasePrepared) {
					hasCachedTerrainShadowBaseHeight = COMPUTE_TERRAIN_SHADOW_BASE(terrainShadowContext);
					terrainShadowBasePrepared = true;
				}
				if (hasCachedTerrainShadowBaseHeight) {
					float3 dirLightDirectionTS = mul(refractedDirLightDirection, tbn).xyz;
					dirDetailedShadow *= EVAL_TERRAIN_DIR_SHADOW(terrainShadowContext, dirLightDirectionTS);
				}
			}
		}
#		elif defined(PARALLAX)
		[branch] if (SharedData::extendedMaterialSettings.EnableParallax)
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#		elif defined(EMAT_ENVMAP)
		[branch] if (complexMaterialParallax)
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexEnvMaskSampler, SampEnvMaskSampler, 3, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#		elif defined(TRUE_PBR) && !defined(LODLANDSCAPE) && !defined(FACEGEN)
		[branch] if (PBRParallax)
		{
			float3 dirLightDirectionTS = mul(refractedDirLightDirection, tbn).xyz;
			float shadowFade = pbrParallaxShadowFade;
#			if defined(VR)
			shadowFade = ExtendedMaterials::GetVRParallaxShadowSizeFade(pbrParallaxShadowContext, dirLightDirectionTS);
#			endif
			dirDetailedShadow *= ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, dirLightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset, shadowFade);
		}
#		endif  // LANDSCAPE
	}
#	endif  // defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

	float dirWorldShadow = 1.0;
	if (inWorld || inReflection)
		dirWorldShadow *= ShadowSampling::GetWorldShadow(input.WorldPosition.xyz, FrameBuffer::CameraPosAdjust[eyeIndex].xyz, eyeIndex);

	dirLightColorMultiplier *= dirWorldShadow;

#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		vertexNormal.xyz = worldNormal.xyz;
		worldNormal.xyz = hairT;
	}
#	endif

#	if defined(SKYLIGHTING_SHADOW_VIS)
	if (useSkylightingShadow)
#		if defined(DEFERRED)
		dirSoftShadow = min(skylightingShadowVisibility, dirMapShadow);
#		else
		dirSoftShadow = min(dirSoftShadow, min(skylightingShadowVisibility, dirMapShadow));
#		endif
#	endif

	float3 diffuseColor = 0.0.xxx;
	float3 specularColor = 0.0.xxx;
	float3 transmissionColor = 0.0.xxx;

	float3 lightsDiffuseColor = 0.0.xxx;
	float3 coatLightsDiffuseColor = 0.0.xxx;
	float3 lightsSpecularColor = 0.0.xxx;

	float3 lodLandDiffuseColor = 0;

#	if defined(WETTERNESS)
#		if defined(DYNAMIC_CUBEMAPS) || defined(DEFERRED)
	float3 wetIndirectNormal = wetnessNormal;
#			if defined(TERRAIN_VARIATION) && defined(LANDSCAPE)
	if (terrainWetIndirectNormalStability > 1e-4) {
		wetIndirectNormal = SafeNormalize3(lerp(wetIndirectNormal, vertexNormal, terrainWetIndirectNormalStability), wetnessNormal);
	}
#			endif
#		endif
	// Directional luminance is already available here and cleanly distinguishes
	// bright exterior rain from dark scenes dominated by local light sources.
	float wetDirectionalLuminance = Color::RGBToLuminance(max(0.0.xxx, SanitizeFloat3(dirLightColor)));
	float wetPointLightDarkness = 1.0 - smoothstep(0.06, 0.22, wetDirectionalLuminance);
	const bool wetLightingVisible = wetnessEnabled && waterRoughnessSpecular < 0.999 && wetnessGlossinessSpecular > 1e-4;
	WetnessLightingState wetnessLightingState = CreateWetnessLightingState(
		wetLightingVisible,
		wetnessNormal,
		worldNormal.xyz,
#		if defined(TRUE_PBR)
		coatWorldNormal,
#		endif
		viewDirection,
		waterRoughnessSpecular,
		wetnessSurface.lightingStrength,
		wetnessSurface.filmHighlightReduction,
		wetDirectSpecularScale,
		wetRaindropRippleMask,
		wetPointLightDarkness,
#		if defined(DYNAMIC_CUBEMAPS)
		wetIndirectNormal,
		wetnessSurface.rainFilmReflectionStrength,
		wetHighlightReflectanceScale,
		wetPuddleSkyReflectionScale,
#		endif
		postRainOverridePhase,
		postRainPuddleReflectionOverrideScale,
		vrWetnessDirectDetailWeight,
		vrWetnessDirectDetailEnabled);
#	endif

#	if defined(TRUE_PBR)
	// Filter the finished shading surface after snow and physical wetness preparation.
#		if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::HairMarschner) == 0)
#		endif
	{
		float3 filterNormal = worldNormal;
#		if defined(MODELSPACENORMALS) && !defined(SKINNED)
		filterNormal = SafeNormalize3(filterNormal, float3(0, 0, 1));
#		endif
		float kernelVariance = SpecularAntialiasing::GetKernelVariance(ddx(filterNormal), ddy(filterNormal));
		material.Roughness = SpecularAntialiasing::FilterRoughness(material.Roughness, kernelVariance);
#		if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
		[branch] if ((PBRFlags & (PBR::Flags::Subsurface | PBR::Flags::TwoLayer)) == PBR::Flags::TwoLayer)
		{
			float coatKernelVariance = kernelVariance;
			[branch] if ((PBRFlags & PBR::Flags::CoatNormal) != 0)
			{
				float3 filterCoatNormal = SafeNormalize3(coatWorldNormal, filterNormal);
				coatKernelVariance = SpecularAntialiasing::GetKernelVariance(ddx(filterCoatNormal), ddy(filterCoatNormal));
			}
			material.CoatRoughness = SpecularAntialiasing::FilterRoughness(material.CoatRoughness, coatKernelVariance);
		}
#		endif
	}
#	endif

#	if defined(TRUE_PBR) && defined(GLINT)
	// Keep the glint cache out of surface preparation and shadow evaluation.
	[branch] if (material.GlintLogMicrofacetDensity > PBR::Constants::GlintEnableThreshold)
	{
		float glintNoise = Random::R1Modified(float(SharedData::FrameCount), (Random::pcg2d(uint2(Stereo::EyeStableNoiseCoord(input.Position.xy, SharedData::BufferDim.xy))) / 4294967296.0).x);
		float2 glintUV = uv;
#		if defined(EMAT)
#			if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
		// Refraction moves the substrate, not the outer surface carrying coating glints.
		if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
			glintUV = uvOriginal;
#			endif
		// Exponent bits retain the invalid-hit guard under FXC's finite-math optimizations.
		if (any((asuint(glintUV) & 0x7f800000u) == 0x7f800000u))
			glintUV = uvOriginal;
#		endif
		// Parallax moves the pattern; original gradients keep its filtering footprint stable.
		Glints::PrecomputeGlints(glintNoise, glintUV, uvOriginal_ddx, uvOriginal_ddy, material.GlintScreenSpaceScale, material.GlintCache);
	}
#	endif

#	if defined(CS_SKIN_SHADING)
	[branch] if (skinEnabled && skinData.sssParams.w > 0 && skinData.sssParams.x > 0)
	{
		// Thickness and SSS width are shared by every direct light on this pixel.
		material.TransmissionProfile = Skin::GetTransmissionProfile(material.Thickness);
	}
#	endif

	// Directiontal Lighting
	DirectContext dirLightContext;
	DirectLightingOutput dirLightOutput;
#	if defined(TRUE_PBR)
	dirLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedDirLightDirection, DirLightDirection, dirLightColor * dirLightColorMultiplier, dirDetailedShadow * parallaxShadow, dirSoftShadow);
	PBR::PrepareDirectEnergyCompensation(material, dirLightContext);
#	else
	dirLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, DirLightDirection, dirLightColor * dirLightColorMultiplier, dirDetailedShadow * parallaxShadow, dirSoftShadow);
#		if defined(CS_SKIN_SHADING)
	if (skinEnabled) {
		float NdotV = saturate(abs(dot(dirLightContext.worldNormal, dirLightContext.viewDir)) + EPSILON_DOT_CLAMP);
		float averageRoughness = lerp(material.Roughness, material.RoughnessSecondary, material.SecondarySpecIntensity);
		material.DirectSpecularEnergyCompensation = BRDF::GGXEnergyCompensation(averageRoughness, NdotV, material.F0);
	}
#		endif
#		if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		dirLightContext.hairShadow = 1.0;
		if (vrAuxDetailEnabled) {
			float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, DirLightDirection, screenNoise, eyeIndex);
			dirLightContext.hairShadow = ApplyVRLightingAuxiliaryShadowWeight(hairShadow, vrAuxDetailWeight);
		}
	}
#		endif
#	endif

	EvaluateLighting(dirLightContext, material, tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, dirLightOutput);
	dirLightOutput.diffuse = SanitizeFloat3(dirLightOutput.diffuse);
	dirLightOutput.specular = SanitizeFloat3(dirLightOutput.specular);
	dirLightOutput.transmission = SanitizeFloat3(dirLightOutput.transmission);
#	if defined(TRUE_PBR)
	dirLightOutput.coatDiffuse = SanitizeFloat3(dirLightOutput.coatDiffuse);
#	endif
#	if defined(WETTERNESS)
	ApplyWetnessDirectLightingOutput(dirLightOutput, dirLightContext, wetnessLightingState.directLightState, false);
#	elif defined(WETNESS_EFFECTS)
	if (waterRoughnessSpecular < 1 && vrAuxDetailEnabled) {
		ApplyWetnessDirectLightingOutput(dirLightOutput, wetnessNormal, dirLightContext, waterRoughnessSpecular, vrAuxDetailWeight);
	}
#	endif

	lightsDiffuseColor += dirLightOutput.diffuse;
	lightsSpecularColor += dirLightOutput.specular * Color::MoonReflectionMultiplier();
#	if defined(TRUE_PBR)
	coatLightsDiffuseColor += dirLightOutput.coatDiffuse;
#		if defined(LOD_LAND_BLEND)
	lodLandDiffuseColor += dirLightColor / Math::PI * saturate(dirLightAngle) * dirLightColorMultiplier * dirDetailedShadow * parallaxShadow;
#		endif
#	endif
	transmissionColor += dirLightOutput.transmission;

#	if !defined(LOD)
#		if !defined(LIGHT_LIMIT_FIX)
	[loop] for (uint lightIndex = 0; lightIndex < numLights; lightIndex++)
	{
		float3 lightDirection = PointLightPosition[eyeIndex * numLights + lightIndex].xyz - input.WorldPosition.xyz;
		float lightDist = length(lightDirection);
		if (lightDist <= EPSILON_DIVISION)
			continue;
		float lightRadius = max(PointLightPosition[eyeIndex * numLights + lightIndex].w, EPSILON_DIVISION);
		float intensityFactor = saturate(lightDist / lightRadius);
		if (intensityFactor == 1)
			continue;

		float intensityMultiplier = 1 - intensityFactor * intensityFactor;
		uint lightFlags = Color::GetVanillaPointLightFlags(lightIndex);
		bool isPointLightLinear = (lightFlags & Color::PointLightFlagLinear) != 0;
		float3 lightColor = Color::PointLight(PointLightColor[lightIndex].xyz, isPointLightLinear, lightFlags) * intensityMultiplier;
		[branch] if (all(lightColor == 0.0)) continue;
		float lightShadow = 1.f;
		if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) {
			if (lightIndex < numShadowLights) {
				lightShadow *= shadowColor[ShadowLightMaskSelect[lightIndex]];
			}
		}

		float3 normalizedLightDirection = lightDirection / lightDist;

		DirectContext pointLightContext;
		DirectLightingOutput pointLightOutput;
#			if defined(TRUE_PBR)
		{
			float3 refractedLightDirection = normalizedLightDirection;
#				if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
			[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
			{
				if (dot(normalizedLightDirection, coatWorldNormal) > 0)
					refractedLightDirection = -refract(-normalizedLightDirection, coatWorldNormal, eta);
			}
#				endif
			pointLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedLightDirection, normalizedLightDirection, lightColor, lightShadow, lightShadow);
		}
#			else
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, normalizedLightDirection, lightColor, lightShadow, lightShadow);
#				if defined(CS_HAIR_SHADING)
		if (SharedData::hairSpecularSettings.Enabled) {
			pointLightContext.hairShadow = 1.0;
			if (vrAuxDetailEnabled) {
				float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, normalizedLightDirection, screenNoise, eyeIndex);
				pointLightContext.hairShadow = ApplyVRLightingAuxiliaryShadowWeight(hairShadow, vrAuxDetailWeight);
			}
		}
#				endif
#			endif
		EvaluateLighting(pointLightContext, material, tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, pointLightOutput);
		pointLightOutput.diffuse = SanitizeFloat3(pointLightOutput.diffuse);
		pointLightOutput.specular = SanitizeFloat3(pointLightOutput.specular);
		pointLightOutput.transmission = SanitizeFloat3(pointLightOutput.transmission);
#			if defined(TRUE_PBR)
		pointLightOutput.coatDiffuse = SanitizeFloat3(pointLightOutput.coatDiffuse);
#			endif
#			if defined(WETTERNESS)
		ApplyWetnessDirectLightingOutput(pointLightOutput, pointLightContext, wetnessLightingState.directLightState, true);
#			elif defined(WETNESS_EFFECTS)
		if (waterRoughnessSpecular < 1 && vrAuxDetailEnabled) {
			ApplyWetnessDirectLightingOutput(pointLightOutput, wetnessNormal, pointLightContext, waterRoughnessSpecular, vrAuxDetailWeight);
		}
#			endif
		lightsDiffuseColor += pointLightOutput.diffuse;
		lightsSpecularColor += pointLightOutput.specular;
#			if defined(TRUE_PBR)
		coatLightsDiffuseColor += pointLightOutput.coatDiffuse;
#			endif
		transmissionColor += pointLightOutput.transmission;
	}

#		else

	uint numClusteredLights = 0;
	uint totalLightCount = LightLimitFix::NumStrictLights;
	uint clusterIndex = 0;
	uint lightOffset = 0;
#			if defined(DEFERRED)
	const bool contactShadowsEnabled = SharedData::lightLimitFixSettings.ContactShadowFlags != 0;
	uint contactShadowOffset = 0;
	uint contactShadowCount = 0;
	uint2 contactShadowFilter = 0;
	bool hasContactShadowRange = false;
	float contactShadowNoise = 0.0;
	bool hasContactShadowNoise = false;
	float2 contactShadowScreenDim = 0.0;
	float3 contactShadowViewPosition = viewPosition;
	const float contactShadowViewDepth = viewPosition.z * contactShadowViewScale;
#			endif
	[branch] if (inWorld && LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex))
	{
		LightLimitFix::LightGrid clusterGrid = LightLimitFix::lightGrid[clusterIndex];
		numClusteredLights = clusterGrid.lightCount;
		totalLightCount += numClusteredLights;
		lightOffset = clusterGrid.offset;
	}

	const bool usePreparedColour = LightLimitFix::UsePreparedPointLightColour(inReflection);
	[loop] for (uint lightIndex = 0; lightIndex < totalLightCount; lightIndex++)
	{
		LightLimitFix::Light light;
		uint clusteredLightIndex = 0;
		bool isClusteredLight = false;
		if (lightIndex < LightLimitFix::NumStrictLights) {
			light = LightLimitFix::StrictLights[lightIndex];
		} else {
			clusteredLightIndex = LightLimitFix::lightList[lightOffset + (lightIndex - LightLimitFix::NumStrictLights)];
			light = LightLimitFix::lights[clusteredLightIndex];
			isClusteredLight = true;

			if (LightLimitFix::IsLightIgnored(light))
				continue;
		}

		float3 lightDirection = light.positionWS[eyeIndex].xyz - input.WorldPosition.xyz;
		float lightDist = length(lightDirection);
		if (lightDist <= EPSILON_DIVISION)
			continue;

#			if defined(ISL)
		float intensityMultiplier = InverseSquareLighting::GetAttenuation(lightDist, light);
		if (intensityMultiplier < 1e-5)
			continue;
#			else
		float intensityFactor = saturate(lightDist / light.radius);
		if (intensityFactor == 1)
			continue;
		float intensityMultiplier = 1 - intensityFactor * intensityFactor;
#			endif

		float3 baseColour = LightLimitFix::GetPointLightColour(light, clusteredLightIndex, usePreparedColour && isClusteredLight);
		float3 lightColor = baseColour * intensityMultiplier * light.fade;
		// Every direct lobe, including transmission and wet film, scales by this color.
		[branch] if (all(lightColor == 0.0)) continue;
		float lightShadow = 1.0;

		float shadowComponent = 1.0;
		if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::DefShadow) {
			if (light.lightFlags & LightLimitFix::LightFlags::Shadow) {
				shadowComponent = shadowColor[light.shadowLightIndex];
				lightShadow *= shadowComponent;
			}
		}

		float3 normalizedLightDirection = lightDirection / lightDist;
		float lightAngle = dot(worldNormal.xyz, normalizedLightDirection.xyz);

		float3 refractedLightDirection = normalizedLightDirection;
#			if defined(TRUE_PBR) && !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
		[branch] if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
		{
			if (dot(normalizedLightDirection, coatWorldNormal) > 0)
				refractedLightDirection = -refract(-normalizedLightDirection, coatWorldNormal, eta);
		}
#			endif

		float parallaxShadow = 1;

#			if defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))
		[branch] if (
			SharedData::extendedMaterialSettings.EnableShadows &&
			!(light.lightFlags & LightLimitFix::LightFlags::Simple) &&
			lightAngle > 0.0 &&
			shadowComponent != 0.0 &&
			parallaxShadowQuality > 0.0)
		{
#				if defined(PARALLAX) || (!defined(LANDSCAPE) && defined(EMAT_ENVMAP))
			float3 lightDirectionTS = normalize(mul(refractedLightDirection, tbn).xyz);
#				endif
#				if defined(PARALLAX)
			[branch] if (SharedData::extendedMaterialSettings.EnableParallax)
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#				elif defined(LANDSCAPE)
			[branch] if (hasTerrainParallaxShadow)
			{
				// Cache unsuccessful preparation too, so flat terrain is rejected once.
				if (!terrainShadowBasePrepared) {
					hasCachedTerrainShadowBaseHeight = COMPUTE_TERRAIN_SHADOW_BASE(terrainShadowContext);
					terrainShadowBasePrepared = true;
				}
				if (hasCachedTerrainShadowBaseHeight) {
					float3 lightDirectionTS = normalize(mul(refractedLightDirection, tbn).xyz);
					parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplierTerrain(input, uv, terrainShadowMipLevels, lightDirectionTS, terrainShadowContext, terrainDirectionalShadowQuality, screenNoise, displacementParams, sharedOffset);
				}
			}
#				elif defined(EMAT_ENVMAP)
			[branch] if (complexMaterialParallax)
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexEnvMaskSampler, SampEnvMaskSampler, 3, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset);
#				elif defined(TRUE_PBR) && !defined(LODLANDSCAPE) && !defined(FACEGEN)
			[branch] if (PBRParallax)
			{
				float3 lightDirectionTS = normalize(mul(refractedLightDirection, tbn).xyz);
				float shadowFade = pbrParallaxShadowFade;
#					if defined(VR)
				shadowFade = ExtendedMaterials::GetVRParallaxShadowSizeFade(pbrParallaxShadowContext, lightDirectionTS);
#					endif
				parallaxShadow = ExtendedMaterials::GetParallaxSoftShadowMultiplier(uv, mipLevel, lightDirectionTS, sh0, TexParallaxSampler, SampParallaxSampler, 0, parallaxShadowQuality, screenNoise, displacementParams, applyMeshTV, meshOffset, shadowFade);
			}
#				endif
		}
#			endif  // defined(EMAT) && (defined(SKINNED) || !defined(MODELSPACENORMALS))

		float contactShadow = 1.0;
#			if defined(DEFERRED)
		const bool isParticleLight = (light.lightFlags & LightLimitFix::LightFlags::Particle) != 0;
		const bool canUseContactShadow = contactShadowsEnabled && vrAuxDetailEnabled && parallaxShadow != 0.0 &&
		                                 LightLimitFix::IsContactShadowReceiverInRange(contactShadowViewDepth, isParticleLight) &&
		                                 lightAngle > 0.0 && shadowComponent != 0.0 && intensityMultiplier > 1e-5 &&
		                                 LightLimitFix::CanUseContactShadows(light, isParticleLight);
		bool isContactShadowCandidate = false;
		[branch] if (canUseContactShadow)
		{
			if (isClusteredLight) {
				if (!hasContactShadowRange) {
					LightLimitFix::GetContactShadowClusterRange(clusterIndex, contactShadowOffset, contactShadowCount, contactShadowFilter);
					hasContactShadowRange = true;
				}
				isContactShadowCandidate = contactShadowCount > 0 && LightLimitFix::IsContactShadowCandidate(clusteredLightIndex, contactShadowOffset, contactShadowCount, contactShadowFilter);
			} else {
				isContactShadowCandidate = !isParticleLight && lightIndex < LightLimitFix::GetStrictContactShadowBudget();
			}
		}
		[branch] if (isContactShadowCandidate)
		{
			if (!hasContactShadowNoise) {
				// The view-space scale preserves each eye's projected ray and is shared by all lights.
				contactShadowViewPosition *= contactShadowViewScale;
				contactShadowScreenDim = LightLimitFix::GetContactShadowScreenDim();
				contactShadowNoise = Random::InterleavedGradientNoise(
					LightLimitFix::GetContactShadowNoiseCoord(input.Position.xy, screenUV, contactShadowScreenDim),
					SharedData::FrameCount);
				hasContactShadowNoise = true;
			}

			contactShadow = LightLimitFix::ContactShadows(contactShadowViewPosition, screenUV, light.positionWS[eyeIndex].xyz, contactShadowNoise, contactShadowScreenDim, isParticleLight, eyeIndex);
			contactShadow = ApplyVRLightingAuxiliaryShadowWeight(contactShadow, vrAuxDetailWeight);
		}
#			endif

		DirectContext pointLightContext;
		DirectLightingOutput pointLightOutput;
		float pointLightShadow = lightShadow * parallaxShadow * contactShadow;
#			if defined(TRUE_PBR)
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, coatWorldNormal, vertexNormal.xyz, refractedViewDirection, viewDirection, refractedLightDirection, normalizedLightDirection, lightColor, pointLightShadow, pointLightShadow);
#			else
		pointLightContext = CreateDirectLightingContext(worldNormal.xyz, vertexNormal.xyz, viewDirection, normalizedLightDirection, lightColor, pointLightShadow, pointLightShadow);
#				if defined(CS_HAIR_SHADING)
		if (SharedData::hairSpecularSettings.Enabled) {
			pointLightContext.hairShadow = 1.0;
			if (vrAuxDetailEnabled) {
				float hairShadow = Hair::HairSelfShadow(input.WorldPosition.xyz, normalizedLightDirection, screenNoise, eyeIndex);
				pointLightContext.hairShadow = ApplyVRLightingAuxiliaryShadowWeight(hairShadow, vrAuxDetailWeight);
			}
		}
#				endif
#			endif
		EvaluateLighting(pointLightContext, material, tbnTr, uvOriginal, uvOriginal_ddx, uvOriginal_ddy, pointLightOutput);
		pointLightOutput.diffuse = SanitizeFloat3(pointLightOutput.diffuse);
		pointLightOutput.specular = SanitizeFloat3(pointLightOutput.specular);
		pointLightOutput.transmission = SanitizeFloat3(pointLightOutput.transmission);
#			if defined(TRUE_PBR)
		pointLightOutput.coatDiffuse = SanitizeFloat3(pointLightOutput.coatDiffuse);
#			endif
#			if defined(WETTERNESS)
		ApplyWetnessDirectLightingOutput(pointLightOutput, pointLightContext, wetnessLightingState.directLightState, true);
#			elif defined(WETNESS_EFFECTS)
		if (waterRoughnessSpecular < 1 && vrAuxDetailEnabled) {
			ApplyWetnessDirectLightingOutput(pointLightOutput, wetnessNormal, pointLightContext, waterRoughnessSpecular, vrAuxDetailWeight);
		}
#			endif

		lightsDiffuseColor += pointLightOutput.diffuse;
		lightsSpecularColor += pointLightOutput.specular;
#			if defined(TRUE_PBR)
		coatLightsDiffuseColor += pointLightOutput.coatDiffuse;
#			endif
		transmissionColor += pointLightOutput.transmission;
	}
#		endif
#	endif

	diffuseColor += lightsDiffuseColor;
	specularColor += lightsSpecularColor;

#	if !defined(LANDSCAPE)
	if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::CharacterLight) {
		float charLightMul = saturate(dot(viewDirection, worldNormal.xyz)) * CharacterLightParams.x + CharacterLightParams.y * saturate(dot(float2(0.164398998, -0.986393988), worldNormal.yz));
		float charLightColor = min(CharacterLightParams.w, max(0, CharacterLightParams.z));
		diffuseColor += (charLightMul * charLightColor).xxx;
	}
#	endif

#	if defined(EYE) && defined(VANILLA_EYE_NORMAL)
	worldNormal.xyz = input.EyeNormal;
#	endif  // EYE

	// sRGB by default, linear if LL on
	float3 emitColor = Color::EmitColor(EmitColor);
#	if !defined(LANDSCAPE) && !defined(LODLANDSCAPE)
	bool hasEmissive = (0x3F & (Permutation::PixelShaderDescriptor >> 24)) == Permutation::LightingTechnique::Glowmap;
#		if defined(TRUE_PBR)
	hasEmissive = hasEmissive || ((PBRFlags & PBR::Flags::HasEmissive) != 0);
#		endif
	[branch] if (hasEmissive)
	{
		// Input TexGlowSampler = linear by default, but Color::Glowmap returns in sRGB if LL disabled
		float4 glowSample;
		MESH_TV_COLOR(glowSample, TexGlowSampler, SampGlowSampler, uv);
		float3 glowColor = Color::Glowmap(glowSample.xyz);
		emitColor *= glowColor;

#		if defined(TRUE_PBR)
		float3 emitVertexColor = PBR::ApplyVertexAOStrength(Color::SrgbToLinear(input.Color.xyz), SharedData::truePBRSettings.VertexAOStrength);

		if (Color::UseLinearLightingColorAdjustments())
			emitColor *= emitVertexColor;
		else
			emitColor *= Color::LinearToSrgb(emitVertexColor);
#		endif  // TRUE_PBR
		// Gamma-space emission discards sign; linear scene emission retains signed intensity.
		if (!Color::UseLinearLightingColorAdjustments())
			emitColor = abs(emitColor);
	}
#	endif

#	if !defined(TRUE_PBR)
	diffuseColor += emitColor.xyz;
#	endif

	IndirectContext indirectContext = (IndirectContext)0;
	IndirectLobeWeights indirectLobeWeights;

#	if defined(MULTI_LAYER_PARALLAX)
	float layerValue = MultiLayerParallaxData.x * TexLayerSampler.Sample(SampLayerSampler, uv).w;
	float3 tangentViewDirection = mul(viewDirection, tbn);
	float3 layerNormal = MultiLayerParallaxData.yyy * (normalColor.xyz * 2.0.xxx + float3(-1, -1, -2)) + float3(0, 0, 1);
	float layerViewAngle = dot(-tangentViewDirection.xyz, layerNormal.xyz) * 2;
	float3 layerViewProjection = -layerNormal.xyz * layerViewAngle.xxx - tangentViewDirection.xyz;
	float2 layerUv = uv * MultiLayerParallaxData.zw + (0.0009765625 * (layerValue / max(abs(layerViewProjection.z), EPSILON_DIVISION))).xx * layerViewProjection.xy;

	float3 layerColor = Color::Diffuse(TexLayerSampler.Sample(SampLayerSampler, layerUv).xyz);

	float mlpBlendFactor = saturate(viewNormalAngle) * (1.0 - baseColor.w);

	// Direct composition and indirect albedo must use the same blended material.
	material.BaseColor = lerp(material.BaseColor, layerColor, mlpBlendFactor);
#	endif  // MULTI_LAYER_PARALLAX

	float3 ambientNormal = worldNormal.xyz;
#	if defined(TREE_ANIM)
	[branch] if (SharedData::foliageLightingSettings.EnableFoliageAmbientFlip != 0)
	{
#		if defined(VR)
		// Use the left-eye model-space reference for both eyes. This preserves the
		// intended backface response without introducing stereo-dependent tree normals.
		float3 foliageAmbientViewDirection = -SafeNormalize3(
			input.WorldPosition.xyz + FrameBuffer::CameraPosAdjust[eyeIndex].xyz - FrameBuffer::CameraPosAdjust[0].xyz,
			float3(0.0, 0.0, 1.0));
#		else
		float3 foliageAmbientViewDirection = viewDirection;
#		endif
		if (dot(ambientNormal, foliageAmbientViewDirection) < 0.0)
			ambientNormal = -ambientNormal;
	}
#	endif
#	if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled) {
		if (SharedData::hairSpecularSettings.HairMode == 1)
			ambientNormal = Hair::GetViewFacingNormal(hairT, viewDirection, vertexNormal.xyz);
		else
			ambientNormal = vertexNormal.xyz;
		screenSpaceNormal = normalize(FrameBuffer::WorldToView(ambientNormal, false, eyeIndex));
	}
#	endif

	float3 directionalAmbientColor = Color::Ambient(max(0, mul(DirectionalAmbient, float4(ambientNormal, 1.0))));

#	if defined(IBL)
	const bool useStaticIBL = SharedData::iblSettings.EnableStaticIBL && !inWorld && !inReflection;
	if (useStaticIBL) {
		directionalAmbientColor = ImageBasedLighting::GetStaticDiffuseIBL(ambientNormal, SampColorSampler);
	}
#	endif

#	if defined(SKYLIGHTING)
	float skylightingDiffuse = 1;
	float skylightingFadeOutFactor = 1.0;
	if (!SharedData::InInterior) {
		skylightingFadeOutFactor = Skylighting::GetFadeOutFactor(positionMSSkylight);
		skylightingDiffuse = Skylighting::EvaluateDiffuse(skylightingSH, ambientNormal, skylightingFadeOutFactor);
	}
#	endif

#	if defined(LANDSCAPE)
	if (SharedData::ShouldDisableTerrainVertexColors())
		input.Color.xyz = 1;
	else
		input.Color.xyz /= max(max(max(input.Color.x, input.Color.y), input.Color.z), EPSILON_DIVISION);
#	endif

#	if defined(HAIR)
	float3 vertexColor = lerp(1, Color::ColorToLinear(TintColor.xyz), Color::ColorToLinear(input.Color.y));
	float vertexAO = 1;
#		if defined(CS_HAIR_SHADING)
	if (SharedData::hairSpecularSettings.Enabled)
		vertexColor = 1;
#		endif
#	elif defined(SKYLIGHTING)
	float3 vertexColor = input.Color.xyz;
#		if defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)
	float vertexAO = 1;
#		else
	float vertexAO = Color::ColorToLinear(max(max(vertexColor.r, vertexColor.g), vertexColor.b).xxx).x;
#		endif
#		if defined(TRUE_PBR)
	vertexAO = lerp(1, vertexAO, SharedData::truePBRSettings.VertexAOStrength);
#		endif
	// Modify skylightingDiffuse such that skylightingDiffuse * vertexAO = min(skylightingDiffuse, vertexAO)
	skylightingDiffuse = saturate(skylightingDiffuse / max(vertexAO, 1e-5));
#		if defined(TRUE_PBR)
	vertexColor = 1;
#		endif
#	else
#		if defined(TRUE_PBR)
	float3 vertexColor = 1;
#		else
	float3 vertexColor = input.Color.xyz;
#		endif
#		if defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)
	float vertexAO = 1;
#		else
	float vertexAO = Color::ColorToLinear(max(max(vertexColor.r, vertexColor.g), vertexColor.b).xxx).x;
#		endif
#	endif  // defined (HAIR)

#	if defined(IBL)
	if (SharedData::iblSettings.EnableIBL) {
		if (!useStaticIBL) {
#		if defined(SKYLIGHTING)
			directionalAmbientColor = ImageBasedLighting::GetDiffuseIBLOccluded(directionalAmbientColor, -ambientNormal, skylightingDiffuse);
#		else
			directionalAmbientColor = ImageBasedLighting::GetDiffuseIBL(directionalAmbientColor, -ambientNormal);
#		endif
		}
	}
#	endif

	directionalAmbientColor = Color::ApplyAmbientBalance(directionalAmbientColor);
#	if defined(SNOW_COVER) && !defined(MODELSPACENORMALS)
	vertexColor.rgb = snowFactor + (1 - snowFactor) * vertexColor.rgb;
#	endif

	float3 reflectionDiffuseColor = diffuseColor + directionalAmbientColor;

#	if defined(TRUE_PBR) && defined(LOD_LAND_BLEND) && !defined(DEFERRED)
	lodLandDiffuseColor += directionalAmbientColor;
#	endif

	float2 screenMotionVector = MotionBlur::GetSSMotionVector(input.WorldPosition, input.PreviousWorldPosition, eyeIndex);

#	if defined(WETTERNESS)
#		if !(defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)) || defined(TREE_ANIM)
	float wetDarkeningEnvMask = 0.0;
#			if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX)
	wetDarkeningEnvMask = envMask;
#			endif
	ApplyWetnessDarkening(
		material,
		porosity,
		viewPosition,
		wetDarkeningEnvMask,
		wetnessEnabled,
		shoreWetnessDarkeningMask,
		wetSurfaceDarkeningMask,
		rainDarkeningAbsorption,
		shoreDarkeningAbsorption);
#		endif
#	elif defined(WETNESS_EFFECTS)
#		if !(defined(FACEGEN) || defined(FACEGEN_RGB_TINT) || defined(EYE)) || defined(TREE_ANIM)
#			if defined(TRUE_PBR)
#				if !defined(LANDSCAPE)
	[branch] if ((PBRFlags & PBR::Flags::TwoLayer) != 0)
	{
		porosity = 0;
	}
	else
#				endif
	{
		porosity = lerp(porosity, 0.0, saturate(sqrt(material.Metallic)));
	}
#			elif defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX)
	porosity = lerp(porosity, 0.0, saturate(sqrt(envMask)));
#			endif
	float wetnessDarkeningAmount = porosity * wetnessGlossinessAlbedo;
	[branch] if (wetnessDarkeningAmount != 0.0 || any(material.BaseColor < 0.0))
		material.BaseColor = lerp(material.BaseColor, pow(abs(material.BaseColor), 1.0 + wetnessDarkeningAmount), 0.5);
#		endif
#	endif

	float4 color = 0;

	indirectContext = CreateIndirectLightingContext(ambientNormal, vertexNormal.xyz, viewDirection);

	IndirectContext lobeContext = indirectContext;
#	if defined(CS_HAIR_SHADING)
	// Hair lobes use the strand tangent without changing the ambient/wetness context.
	if (SharedData::hairSpecularSettings.Enabled)
		lobeContext.worldNormal = hairT;
#	endif
	GetIndirectLobeWeights(indirectLobeWeights, lobeContext, material, uvOriginal);

#	if defined(WETTERNESS)
#		if defined(DYNAMIC_CUBEMAPS)
	float3 wetnessReflectance = GetWetnessIndirectReflectance(
		indirectLobeWeights,
		indirectContext,
		wetnessLightingState.indirectLightState);
#		else
	float3 wetnessReflectance = 0.0;
#		endif
#	elif defined(WETNESS_EFFECTS)
#		if defined(DYNAMIC_CUBEMAPS)
	float3 wetnessReflectance = 0.0;
	[branch] if (waterRoughnessSpecular < 1.0)
		wetnessReflectance = CS_GET_WETNESS_INDIRECT(indirectLobeWeights, wetnessNormal, waterRoughnessSpecular, indirectContext);
#		else
	float3 wetnessReflectance = 0.0;
#		endif
#	endif
#	if defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE)
	indirectLobeWeights.specular *= envMask;
#	endif

#	if !defined(TRUE_PBR)
	if (Lighting::HasSpecular())
		specularColor *= MaterialData.yyy;
#	endif

#	if defined(TRUE_PBR)
	{
		float3 directLightsDiffuseInput = diffuseColor * material.BaseColor;
		[branch] if ((PBRFlags & PBR::Flags::ColoredCoat) != 0)
		{
			directLightsDiffuseInput = lerp(directLightsDiffuseInput, material.CoatColor * coatLightsDiffuseColor, material.CoatStrength);
		}

		color.xyz += directLightsDiffuseInput;
	}

	// Fixes white items in UI for VR
	[branch] if ((PBRFlags & PBR::Flags::HasEmissive) != 0)
	{
		color.xyz += emitColor.xyz;
	}
#	else
	color.xyz += diffuseColor * material.BaseColor;
#	endif

	color.xyz += indirectLobeWeights.diffuse * directionalAmbientColor;
	color.xyz += transmissionColor;

	color.xyz *= vertexColor;

#	if defined(SNOW)
	if (useSnowSpecular)
#		if defined(SNOW_COVER)
		specularColor *= snowFactor;
#		else
		specularColor = 0;
#		endif
#	endif

#	if !defined(TRUE_PBR)
	// Vanilla specular needs gamma-to-linear conversion; PBR specular is already in linear space.
	specularColor = Color::IrradianceToLinear(specularColor);
#	endif

	diffuseColor = reflectionDiffuseColor;

#	if defined(EYE)
	const float eyeSpecularBrightness = EyeAppearance::SpecularMultiplier();
	specularColor *= eyeSpecularBrightness;
	envColor *= eyeSpecularBrightness;
#		if defined(DEFERRED) || defined(DYNAMIC_CUBEMAPS)
	indirectLobeWeights.specular *= eyeSpecularBrightness;
#		else
	// The ambient fallback is composed in the scene's current lighting space.
	indirectLobeWeights.specular *= EyeAppearance::SpecularMultiplier(false);
#		endif
#	endif

#	if (defined(ENVMAP) || defined(MULTI_LAYER_PARALLAX) || defined(EYE))
#		if defined(DYNAMIC_CUBEMAPS)
	if (!dynamicCubemap)
#		endif
		specularColor += envColor * Color::IrradianceToLinear(diffuseColor);
	indirectLobeWeights.diffuse += envColor;
#	endif

#	if defined(EMAT_ENVMAP)
	specularColor *= complexSpecular;
#	endif  // defined (EMAT) && defined(ENVMAP)

#	if defined(LOD_LAND_BLEND) && defined(TRUE_PBR)
	{
		lodLandDiffuseColor += directionalAmbientColor;
		float3 litLodLandColor = vertexColor * lodLandColor.xyz * lodLandFadeFactor * lodLandDiffuseColor;
		color.xyz = lerp(color.xyz * Color::PBRLightingScale, litLodLandColor, lodLandBlendFactor);

		specularColor = lerp(specularColor * Color::PBRLightingScale, 0, lodLandBlendFactor);
		indirectLobeWeights.diffuse = lerp(indirectLobeWeights.diffuse * Color::PBRLightingScale, vertexColor * lodLandColor.xyz * lodLandFadeFactor, lodLandBlendFactor);
		indirectLobeWeights.specular = lerp(indirectLobeWeights.specular, 0, lodLandBlendFactor);
		material.Roughness = lerp(material.Roughness, 1, lodLandBlendFactor);
	}
#	elif defined(TRUE_PBR)
	color.xyz *= Color::PBRLightingScale;
	specularColor *= Color::PBRLightingScale;
	indirectLobeWeights.diffuse *= Color::PBRLightingScale;
#	endif

	float3 baseMaterialCubemapSpecular = indirectLobeWeights.specular;
#	if defined(WETTERNESS) && defined(DYNAMIC_CUBEMAPS)
	baseMaterialCubemapSpecular *= (1.0 - wetRainCubemapSuppression);
#	endif

#	if !defined(DEFERRED)
#		if defined(DYNAMIC_CUBEMAPS)
#			if defined(SKYLIGHTING)
	bool needsSpecularSkylighting = any(baseMaterialCubemapSpecular > 0.0);
#				if defined(WETTERNESS)
	needsSpecularSkylighting = needsSpecularSkylighting || any(wetnessReflectance > 0.0);
#				elif defined(WETNESS_EFFECTS)
	needsSpecularSkylighting = needsSpecularSkylighting || (waterRoughnessSpecular < 1.0 && any(wetnessReflectance > 0.0));
#				endif
	sh2 skylightingSpecularSH = skylightingSH;
	float skylightingSpecularFadeOut = 1.0;
	[branch] if (inWorld && needsSpecularSkylighting)
	{
		skylightingSpecularFadeOut = Skylighting::GetHorizontalFadeOutFactor(positionMSSkylight);
		skylightingSpecularSH = Skylighting::SampleSpecular(skylightingSH, positionMSSkylight, skylightingSampleNormal, skylightingSpecularFadeOut);
	}
	if (any(baseMaterialCubemapSpecular > 0))
		specularColor += baseMaterialCubemapSpecular * SanitizeFloat3(DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(screenUV, worldNormal, vertexNormal, viewDirection, material.Roughness, skylightingSpecularSH, skylightingSpecularFadeOut));
#				if defined(WETTERNESS)
	specularColor += GetWetnessCubemapContribution(screenUV, wetIndirectNormal, vertexNormal, viewDirection, waterRoughnessSpecular, wetnessReflectance, postRainBlend, postRainCubemapGlareReductionFromClarity, skylightingSpecularSH, skylightingSpecularFadeOut);
#				elif defined(WETNESS_EFFECTS)
	if (waterRoughnessSpecular < 1 && any(wetnessReflectance > 0))
		specularColor += wetnessReflectance * SanitizeFloat3(DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(screenUV, wetnessNormal, vertexNormal, viewDirection, waterRoughnessSpecular, skylightingSpecularSH, skylightingSpecularFadeOut));
#				endif
#			else
	if (any(baseMaterialCubemapSpecular > 0))
		specularColor += baseMaterialCubemapSpecular * SanitizeFloat3(DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(screenUV, worldNormal, vertexNormal, viewDirection, material.Roughness));
#				if defined(WETTERNESS)
	specularColor += GetWetnessCubemapContribution(screenUV, wetIndirectNormal, vertexNormal, viewDirection, waterRoughnessSpecular, wetnessReflectance, postRainBlend, postRainCubemapGlareReductionFromClarity);
#				elif defined(WETNESS_EFFECTS)
	if (waterRoughnessSpecular < 1 && any(wetnessReflectance > 0))
		specularColor += wetnessReflectance * SanitizeFloat3(DynamicCubemaps::GetDynamicCubemapSpecularIrradiance(screenUV, wetnessNormal, vertexNormal, viewDirection, waterRoughnessSpecular));
#				endif
#			endif
#		else
	if (any(baseMaterialCubemapSpecular > 0))
		color.xyz += indirectLobeWeights.specular * directionalAmbientColor;
#		endif
#	endif

	float3 outputAlbedo = indirectLobeWeights.diffuse * vertexColor.xyz;

	directionalAmbientColor *= outputAlbedo;

#	if defined(SKYLIGHTING)
#		if defined(IBL)
	if (!(SharedData::iblSettings.EnableIBL || useStaticIBL))
#		endif
	{
		Skylighting::ApplySkylighting(color.xyz, directionalAmbientColor, outputAlbedo, skylightingDiffuse);
	}
#	endif

#	if defined(EYE)
	const float eyeBrightness = EyeAppearance::BrightnessMultiplier(false);
	const float eyeBrightnessLinear = EyeAppearance::BrightnessMultiplier(true);
	color.xyz *= eyeBrightness;
	outputAlbedo *= eyeBrightness;
	directionalAmbientColor *= eyeBrightness;
	specularColor *= eyeBrightnessLinear;
	indirectLobeWeights.specular *= eyeBrightnessLinear;
#	endif

#	if !defined(DEFERRED)
	color.xyz = Color::IrradianceToGamma(Color::IrradianceToLinear(color.xyz) + specularColor);
	float3 fogColor = Color::Fog(input.FogParam.xyz);
#		if defined(IBL)
	if (SharedData::iblSettings.EnableIBL) {
		fogColor = ImageBasedLighting::GetFogIBLColor(fogColor);
	}
#		endif
	fogColor = AdaptiveBalanceAppearance::ApplyFog(fogColor);
	if ((Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting) != 0)
		fogColor = 0.0;
	if (FrameBuffer::FrameParams.y && FrameBuffer::FrameParams.z)
		color.xyz = FogColor.w * lerp(color.xyz, fogColor, Color::FogAlpha(input.FogParam.w));
#	endif

	color.xyz = SanitizeSceneColor(color.xyz);
	specularColor = SanitizeSceneColor(specularColor);
	indirectLobeWeights.diffuse = SanitizeFloat3(indirectLobeWeights.diffuse);
	indirectLobeWeights.specular = SanitizeFloat3(indirectLobeWeights.specular);
	screenSpaceNormal = SafeNormalize3(screenSpaceNormal, float3(0.0, 0.0, 1.0));
	if (!(material.Roughness == material.Roughness) || abs(material.Roughness) > 1.0e8) {
		material.Roughness = 1.0;
	} else {
		material.Roughness = saturate(material.Roughness);
	}

#	if defined(TESTCUBEMAP) && defined(ENVMAP) && defined(DYNAMIC_CUBEMAPS)
	baseColor.xyz = 0.0;
	specularColor = 0.0;
	diffuseColor = 0.0;
	dynamicCubemap = true;
	envColor = 1.0;
	material.Roughness = 0.0;
	color.xyz = 0;
#	endif

#	if defined(LANDSCAPE) && !defined(LOD_LAND_BLEND)
	psout.Diffuse.w = 0;
#	else
#		if !defined(DO_ALPHA_TEST) || defined(SPARKLE)
	float alpha = EvaluateMaterialAlpha(input, baseColor.w, uvOriginal, alphaParallax);
#		endif

#		if defined(ANISOTROPIC_ALPHA)
	// Uniform alpha material settings
	uint AlphaMaterialModel = ExtendedTranslucency::GetMaterialModelFromDescriptor(Permutation::ExtraFeatureDescriptor);
	float AlphaMaterialReduction = 0.f;
	float AlphaMaterialSoftness = 0.f;
	float AlphaMaterialStrength = 0.f;
	[branch] if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::Default)
	{
		AlphaMaterialModel = SharedData::extendedTranslucencySettings.MaterialModel;
		AlphaMaterialReduction = SharedData::extendedTranslucencySettings.Reduction;
		AlphaMaterialSoftness = SharedData::extendedTranslucencySettings.Softness;
		AlphaMaterialStrength = SharedData::extendedTranslucencySettings.Strength;
	}

	[branch] if (ExtendedTranslucency::IsValidMaterial(AlphaMaterialModel))
	{
		if (alpha >= 0.0156862754 && alpha < 1.0) {
			float originalAlpha = alpha;
			alpha = alpha * (1.0 - AlphaMaterialReduction);
			[branch] if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::AnisotropicFabric)
			{
#			if defined(SKINNED) || !defined(MODELSPACENORMALS)
				alpha = ExtendedTranslucency::GetViewDependentAlphaFabric2D(alpha, viewDirection, tbnTr);
#			else
				alpha = ExtendedTranslucency::GetViewDependentAlphaFabric1D(alpha, viewDirection, worldNormal.xyz);
#			endif
			}
			else if (AlphaMaterialModel == ExtendedTranslucency::MaterialModel::IsotropicFabric)
			{
				alpha = ExtendedTranslucency::GetViewDependentAlphaFabric1D(alpha, viewDirection, worldNormal.xyz);
			}
			else
			{
				alpha = ExtendedTranslucency::GetViewDependentAlphaNaive(alpha, viewDirection, worldNormal.xyz);
			}
			alpha = saturate(ExtendedTranslucency::SoftClamp(alpha, 2.0f - AlphaMaterialSoftness));
			alpha = lerp(alpha, originalAlpha, AlphaMaterialStrength);
		}
	}
#		endif  // ANISOTROPIC_ALPHA

	psout.Diffuse.w = alpha;
#	endif

#	if defined(LIGHT_LIMIT_FIX) && defined(LLFDEBUG)
	if (SharedData::lightLimitFixSettings.EnableLightsVisualisation) {
		if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 0) {
			psout.Diffuse.xyz = Color::TurboColormap(LightLimitFix::NumStrictLights >= 7.0);
		} else if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 1) {
			psout.Diffuse.xyz = Color::TurboColormap((float)LightLimitFix::NumStrictLights / 15.0);
		} else if (SharedData::lightLimitFixSettings.LightsVisualisationMode == 2) {
			psout.Diffuse.xyz = Color::TurboColormap((float)numClusteredLights / MAX_CLUSTER_LIGHTS);
		} else {
			psout.Diffuse.xyz = shadowColor.xyz;
		}
		baseColor.xyz = 0.0;
	} else {
		psout.Diffuse.xyz = color.xyz;
	}
#	else
	psout.Diffuse.xyz = color.xyz;
#	endif  // defined(LIGHT_LIMIT_FIX)

	psout.MotionVectors.xy = screenMotionVector.xy;
	psout.MotionVectors.zw = float2(0, psout.Diffuse.w);

#	if defined(DEFERRED)

#		if defined(TERRAIN_BLENDING)
	[flatten] if (SharedData::terrainBlendingSettings.Enabled)
	{
		psout.Diffuse.w = blendFactorTerrain;
	}
#		endif

	psout.MotionVectors.zw = float2(0.0, psout.Diffuse.w);
	psout.Specular = float4(specularColor, psout.Diffuse.w);
	psout.Albedo = float4(outputAlbedo, psout.Diffuse.w);

#		if defined(WETTERNESS)
	ApplyWetnessDeferredOutput(
		indirectLobeWeights,
		material,
		screenSpaceNormal,
		wetRainCubemapSuppression,
		wetnessGlossinessSpecular,
		wetnessReflectance,
		waterRoughnessSpecular,
		wetIndirectNormal,
		eyeIndex);
#		elif defined(WETNESS_EFFECTS)
	indirectLobeWeights.specular += wetnessReflectance;
	// The single deferred reflection lobe follows the water film only when it is smoother.
	if (waterRoughnessSpecular < material.Roughness) {
		screenSpaceNormal = normalize(FrameBuffer::WorldToView(wetnessNormal, false, eyeIndex));
		material.Roughness = waterRoughnessSpecular;
	}
#		endif

	psout.Reflectance = float4(saturate(indirectLobeWeights.specular), psout.Diffuse.w);
	psout.NormalGlossiness = float4(GBuffer::EncodeNormal(screenSpaceNormal), saturate(1.0 - material.Roughness), psout.Diffuse.w);

#		if defined(VR_STEREO_OPT) && !defined(SNOW)
	// VR stereo reprojection: write POM depth offset to dedicated texture (u7) for StereoBlendCS.
	// hasPOM disambiguates "POM ran at geometry plane (pixelOffset=0.5)" from "POM did not run".
	// -1.0 is the explicit no-POM sentinel (R16_FLOAT supports negatives); StereoBlendCS checks >= 0.
	PomOffsetTex[uint2(input.Position.xy)] = hasPOM ? pixelOffset : Stereo::POM_NO_DATA;
#		endif

	float masksZ = Color::RGBToYCoCg(directionalAmbientColor).x;

#		if defined(SSS) && (defined(SKIN) || defined(HAIR))
	float humanClass = 0.0;
	if (!(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsBeastRace)) {
		humanClass = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::IsFemale) ? 2.0 : 1.0;
	}

	float sssMask = 0.0;
#			if defined(SKIN)
	sssMask = saturate(baseColor.a);
#				if defined(CS_SKIN_SHADING)
	if (skinEnabled)
		sssMask *= skinData.sssParams.z;
#				endif
#			elif defined(HAIR)
	float a = saturate(baseColor.a);
	// Fixed, low-cost transition mask for brow/hairline blending in Burley SSS.
	// This avoids derivative/depth-gated behavior and keeps runtime cost stable.
	const float kHairTransitionStrength = 0.35;
	const float2 kHairTransitionEdgeRange = float2(0.02, 0.20);
	const float2 kHairTransitionBandRange = float2(0.35, 0.70);
	float edgeRamp = smoothstep(kHairTransitionEdgeRange.x, kHairTransitionEdgeRange.y, a);
	float midBand = 1.0 - smoothstep(kHairTransitionBandRange.x, kHairTransitionBandRange.y, a);
	sssMask = saturate(kHairTransitionStrength * edgeRamp * midBand);
#			endif
#			if defined(FUR_SHELLS)
	if (input.FurShell > 0.0)
		sssMask = 0.0;
#			endif
	psout.Masks = float4(saturate(sssMask), humanClass, masksZ, psout.Diffuse.w);
#		else
	psout.Masks = float4(0, 0, masksZ, psout.Diffuse.w);
#		endif

	// Cleared zero means no vertex occlusion in either mask layout.
#		if defined(CHARACTER_CATEGORY)
	const uint characterCategory =
		(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::CharacterExcluded) != 0u ?
			CharacterCategoryMask::Excluded :
			((Permutation::ExtraShaderDescriptor &
				 Permutation::ExtraFlags::CharacterCategoryMask) >>
				Permutation::ExtraFlags::CharacterCategoryShift);
	psout.Masks2 = CharacterCategoryMask::Encode(
		1.0 - vertexAO, characterCategory, psout.Diffuse.w,
		(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::CharacterFocusFadeMask) >>
			Permutation::ExtraFlags::CharacterFocusFadeShift);
#		else
	psout.Masks2 = float4(1.0 - vertexAO, 0, 0, psout.Diffuse.w);
#		endif

	const bool additiveLighting = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::AdditiveLighting) != 0;
	ApplyDeferredMaterialCoverage(psout.Diffuse.w, screenNoise, additiveLighting, psout.NormalGlossiness.w, psout.Reflectance.w);
#	endif

#	if defined(EMAT)
#		undef COMPUTE_TERRAIN_SHADOW_BASE
#		undef EVAL_TERRAIN_DIR_SHADOW
#		undef LANDSCAPE_PARALLAX_ENABLED
#	endif

#	if defined(FUR_SHELLS_DEPTH)
	psout = (PS_OUTPUT)0;
#	endif

	return psout;
}
#endif  // PSHADER
