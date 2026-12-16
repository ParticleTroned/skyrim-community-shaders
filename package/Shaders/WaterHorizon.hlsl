#include "Common/Color.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/MotionBlur.hlsli"
#include "Common/WaterHorizonDepth.hlsli"
#include "Common/WaterSurfaceShading.hlsli"

cbuffer HorizonData : register(b0)
{
	float4 DeepColour;
	float4 ReflectionColour;
	float4 FogNear;
	float4 FogFar;
	float4 FogParameters;
	float4 SurfaceParameters;
	float4 ViewParameters;
};

struct VertexOutput
{
	float4 position: SV_Position;
	float3 farPosition: TEXCOORD0;
	float4 waterClip: SV_ClipDistance0;
	nointerpolation uint eye: TEXCOORD1;
};

#ifdef VSHADER
#	ifdef HORIZON_HAZE
VertexOutput main(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
	VertexOutput output;
	uint eye = instance;
	float farDepth = ViewParameters.y != 0 ? 0.0 : 1.0;
	float4 farView = mul(FrameBuffer::CameraProjInverse[eye], float4(0, 0, farDepth, 1));
	// Keep the entire band inside the far clip so nearer surfaces can occlude it.
	float radius = 0.9 * abs(farView.z / farView.w) * rsqrt(1 + ReflectionColour.w * ReflectionColour.w);
	float3 origin = mul(FrameBuffer::CameraViewInverse[eye], float4(0, 0, 0, 1)).xyz;
	uint corner = vertex % 6;
	uint column = (corner == 1 || corner >= 4) ? 1 : 0;
	uint row = (corner == 2 || corner == 3 || corner == 5) ? 1 : 0;
	float angle = (vertex / 6 + column) * (6.283185307179586 / HORIZON_HAZE_SEGMENTS);
	float sine, cosine;
	sincos(angle, sine, cosine);
	float3 position = origin + radius * float3(cosine, sine, (row ? 1 : -1) * ReflectionColour.w);
	output.farPosition = position;
	output.position = mul(FrameBuffer::CameraViewProj[eye], float4(position, 1));
	float height = SurfaceParameters.x - FrameBuffer::CameraPosAdjust[eye].z;
	output.waterClip = float4(output.position.w - output.position.x, output.position.w + output.position.x, origin.z > height ? 1 : -1, 1);
#		ifdef VR
	output.position.x = output.position.x * 0.5 + (eye == 0 ? -0.5 : 0.5) * output.position.w;
#		endif
	if (!isfinite(radius) || radius <= 0 || !all(isfinite(output.position))) {
		output.position = float4(0, 0, 0, 1);
		output.waterClip = -1;
	}
	output.eye = eye;
	return output;
}
#	else
VertexOutput main(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
	VertexOutput output;
	uint eye = instance;
	float2 uv = float2((vertex << 1) & 2, vertex & 2);
	float2 ndc = uv * float2(2, -2) + float2(-1, 1);
	float farDepth = ViewParameters.y != 0 ? 0.0 : 1.0;
	float4 farPosition = mul(FrameBuffer::CameraViewProjInverse[eye], float4(ndc, farDepth, 1));
	output.farPosition = farPosition.xyz / farPosition.w;
	float height = SurfaceParameters.x - FrameBuffer::CameraPosAdjust[eye].z;
	// Native water can end before the far plane; fill uncovered sky below the waterline.
	float3 origin = mul(FrameBuffer::CameraViewInverse[eye], float4(0, 0, 0, 1)).xyz;
	output.waterClip = float4(origin.z - output.farPosition.z, origin.z > height ? 1 : -1, 1 - ndc.x, 1 + ndc.x);

	float depth = ViewParameters.y != 0 ? 1.0 - WaterHorizonDepth::FoldedDepth : WaterHorizonDepth::FoldedDepth;
	output.position = float4(ndc, depth, 1);
#		ifdef VR
	output.position.x = output.position.x * 0.5 + (eye == 0 ? -0.5 : 0.5);
#		endif
	output.eye = eye;
	return output;
}
#	endif
#endif

#ifdef PSHADER
TextureCube<float4> Environment : register(t0);
Texture2D<float> OpaqueDepth : register(t1);
SamplerState EnvironmentSampler : register(s0);

struct PixelOutput
{
	float4 colour: SV_Target0;
#	ifndef HORIZON_HAZE
	float2 motion: SV_Target1;
	float4 waterMask: SV_Target2;
#	endif
};

PixelOutput main(VertexOutput input)
{
	PixelOutput output;
#	ifndef HORIZON_HAZE
	// The far-depth margin must not overwrite terrain at the last representable depths.
	float opaqueDepth = OpaqueDepth.Load(int3(input.position.xy, 0));
	clip(opaqueDepth == (ViewParameters.y != 0 ? 0.0 : 1.0) ? 1.0 : -1.0);
#	endif
	uint eye = input.eye;
	float height = SurfaceParameters.x - FrameBuffer::CameraPosAdjust[eye].z;
	float3 origin = mul(FrameBuffer::CameraViewInverse[eye], float4(0, 0, 0, 1)).xyz;
	float3 direction = normalize(input.farPosition - origin);
#	ifdef HORIZON_HAZE
	float horizontal = max(length(direction.xy), 1e-7);
	float fade = abs(direction.z) / max(horizontal * ReflectionColour.w, 1e-7);
	clip(1 - fade);
	float alpha = 1 - smoothstep(0, 1, fade);
	float3 fogColour = AdaptiveBalanceAppearance::ApplyFog(Color::Fog(FogFar.rgb));
	output.colour = float4(fogColour * ViewParameters.x, alpha);
#	else
	float distance = min((height - origin.z) / min(direction.z, -1e-7), 1e8);
	float3 position = origin + direction * distance;
	float3 reflected = float3(direction.xy, -direction.z);
	float3 reflection = ReflectionColour.rgb * SurfaceParameters.y;
	[branch] if (ViewParameters.z != 0)
	{
		float3 environment = Color::IrradianceToGamma(Color::IrradianceToLinear(Environment.SampleLevel(EnvironmentSampler, reflected, 0).rgb));
		reflection = ApplyWaterReflectionStrength(ReflectionColour.rgb, environment, SurfaceParameters.y, eye);
	}
	float specularAmount = 1;
	float fresnel = ApplyWaterFresnel(1 - saturate(-direction.z), DeepColour.w);
	[branch] if (SharedData::waterAppearanceSettings.Enabled)
	{
		reflection *= SharedData::waterAppearanceSettings.GlobalReflectionAmount;
		specularAmount = SharedData::waterAppearanceSettings.SunSpecularMultiplier;
	}
	float3 diffuse = Color::Water(DeepColour.rgb);
	[branch] if (ViewParameters.w != 0)
		diffuse = ApplyUnifiedWaterBaseTint(diffuse);
	float3 colour = lerp(diffuse, reflection, fresnel);
	float highlight = SurfaceParameters.z > 0 ? pow(saturate(dot(reflected, SharedData::DirLightDirection.xyz)), SurfaceParameters.z) : 1.0;
	colour += Color::DirectionalLight(SharedData::DirLightColor.rgb, SharedData::linearLightingSettings.isDirLightLinear) *
	          highlight * SurfaceParameters.w * specularAmount * Color::MoonReflectionMultiplier();
	float fog = min(FogParameters.w, pow(saturate((distance - FogParameters.x) / max(FogParameters.y - FogParameters.x, 1)), max(FogParameters.z, 0.01)));
	float3 fogColour = AdaptiveBalanceAppearance::ApplyFog(Color::Fog(lerp(FogNear.rgb, FogFar.rgb, fog)));
	colour = lerp(colour, fogColour, Color::FogAlpha(fog));
	output.colour = float4(ApplyWaterAppearanceBrightness(colour) * ViewParameters.x, 0);
	float3 previousPosition = position + FrameBuffer::CameraPosAdjust[eye].xyz - FrameBuffer::CameraPreviousPosAdjust[eye].xyz;
	float2 motion = MotionBlur::GetSSMotionVector(float4(position, 1), float4(previousPosition, 1), eye);
	output.motion = all(isfinite(motion)) ? motion : 0;
	output.waterMask = float4(0, 0, -direction.z, 0);
#	endif
	return output;
}
#endif
