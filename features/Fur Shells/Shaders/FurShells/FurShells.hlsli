#ifndef __FUR_SHELLS_HLSLI__
#define __FUR_SHELLS_HLSLI__

#include "Common/PerformanceCostReference.hlsli"
#include "Common/VRStereoEffects.hlsli"

namespace FurShells
{
	struct Dynamics
	{
		float4 Wind;
		float WetStrength;
		float3 Inertia;
		float4 TouchEye[2];
		float TouchCount;
		float TouchStrength;
		float TouchDebug;
		float TouchPad;
		float4 TouchA[12];
		float4 TouchB[12];
		float4 TouchMove[12];
	};

	// VS and PS bind the same buffer at stage-specific slots; b13 is the VR constant buffer and the other slots are taken by Lighting.
#if defined(VSHADER)
	cbuffer FurShellData : register(b7)
#else
	cbuffer FurShellData : register(b10)
#endif
	{
		float Length;
		float ShellCount;
		float Droop;
		float RootThreshold;
		float TipThreshold;
		float RootDarkening;
		float ShellColor;
		float RootTest;
		float Density;
		float TipWeight;
		float SingleChannel;
		float Pad;
		float4 PreviousShape;
		Dynamics Current;
		Dynamics Previous;
	};

#if defined(PSHADER)
	Texture2D<float4> TexShell : register(t124);
	Texture2D<float4> TexDepth : register(t125);

	/** Selects coverage from the shell format, clamping signed single-channel masks to valid coverage. */
	float GetStrandAlpha(float4 shellSample)
	{
		return SingleChannel > 0.0 ? saturate(shellSample.r) : shellSample.a;
	}

	static const float RootSlopeBias = 0.25;
	static const float RootTexelAreaMin = 0.25;
	static const float RootTexelAreaMax = 4.0;
	static const float RootTexelConditioningMin = 0.25;

	bool IsRootCovered(float4 rootPosition, uint eyeIndex)
	{
		bool covered = false;
		[branch] if (RootTest > 0.0)
		{
			uint width, height;
			TexDepth.GetDimensions(width, height);
			float inverseDepth = rcp(rootPosition.w > 0.0 ? rootPosition.w : 1.0);
			float2 uv = rootPosition.xy * inverseDepth * float2(0.5, -0.5) + 0.5;
			float2 texel = uv;
			float2 scaledDimensions = FrameBuffer::DynamicResolutionParams1.xy * float2(width, height);
			float2 uvToTexel = scaledDimensions;
#	if defined(VR)
			texel.x = (texel.x + eyeIndex) * 0.5;
			uvToTexel.x *= 0.5;
#	endif
			texel *= scaledDimensions;
			// Per-eye derivatives exclude eye selection, clamping and per-pixel validity branches.
			float2 texelDx = ddx(uv) * uvToTexel;
			float2 texelDy = ddy(uv) * uvToTexel;
			float2 depthSlope = float2(ddx(rootPosition.w), ddy(rootPosition.w));
			float2 inverseSlope = float2(ddx(inverseDepth), ddy(inverseDepth));
			float determinant = texelDx.x * texelDy.y - texelDx.y * texelDy.x;
			float maxStretch = max(dot(texelDx, texelDx), dot(texelDy, texelDy));
			if (rootPosition.w > 0.0 && all(uv >= 0.0) && all(uv <= 1.0)) {
				float2 sampleUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(Stereo::ConvertToStereoUV(uv, eyeIndex));
#	if defined(VR)
				sampleUV = VRStereoEffects::ClampDynamicStereoUVToEyeTexel(sampleUV, eyeIndex, uint2(width, height), FrameBuffer::DynamicResolutionParams1.xy);
#	endif
				uint2 activeDimensions = min(max(uint2(scaledDimensions), 1u), uint2(width, height));
				int3 sampleCoord = int3(sampleUV * float2(width, height), 0);
				sampleCoord.xy = clamp(sampleCoord.xy, int2(0, 0), int2(activeDimensions) - 1);
				float rootDepth = rootPosition.w;
				float slope = abs(depthSlope.x) + abs(depthSlope.y);
				[flatten] if (determinant > RootTexelAreaMin && determinant < RootTexelAreaMax && determinant > RootTexelConditioningMin * maxStretch)
				{
					// Reciprocal depth is affine across the projected root triangle, even at grazing angles.
					float2 gradient = float2(inverseSlope.x * texelDy.y - inverseSlope.y * texelDx.y, inverseSlope.y * texelDx.x - inverseSlope.x * texelDy.x) / determinant;
					float sampleInverseDepth = inverseDepth + dot(gradient, float2(sampleCoord.xy) + 0.5 - texel);
					if (sampleInverseDepth > 0.0) {
						rootDepth = rcp(sampleInverseDepth);
						slope = RootSlopeBias * (abs(gradient.x) + abs(gradient.y)) * rootDepth * rootDepth;
					}
				}
				float sceneDepth = SharedData::GetScreenDepth(TexDepth.Load(sampleCoord).x);
				float bias = 0.03 + slope + 2e-8 * rootPosition.w * rootPosition.w;
				covered = sceneDepth < rootDepth - bias;
			}
		}
		return covered;
	}

	static const float CoverageSpread = 0.75;
	static const float CoverageLod = 3.0;

	float GetCoverage(float alpha, float threshold, float2 uv)
	{
		uint width, height, levels;
		TexShell.GetDimensions(0, width, height, levels);
		float2 dx = ddx(uv) * float2(width, height);
		float2 dy = ddy(uv) * float2(width, height);
		float lod = 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-8)) + SharedData::MipBias;
		float spread = CoverageSpread * saturate(lod / CoverageLod) * alpha;
		return saturate((alpha + spread - threshold) / max(2.0 * spread, 1e-4));
	}
#endif

#if defined(VSHADER) && defined(MODELSPACENORMALS)
	Texture2D<float4> TexModelNormal : register(t126);

	float3 GetModelNormal(float2 uv)
	{
		uint width, height, levels;
		TexModelNormal.GetDimensions(0, width, height, levels);
		uint mip = min(uint(max(int(firstbithigh(max(width, height))), 9) - 9), max(levels, 1u) - 1u);
		uint2 size = max(uint2(width, height) >> mip, 1u);
		uint2 texel = min(uint2(frac(uv) * float2(size)), size - 1u);
		float3 normal = TexModelNormal.Load(int3(texel, mip)).xzy * 2.0 - 1.0;
		return normal * rsqrt(max(dot(normal, normal), 1e-6));
	}
#endif

#if defined(VSHADER)
	static const float TouchBend = 0.5;
	static const float TouchMarginScale = 0.25;
	static const float TouchMinMargin = 0.3;
	static const float TouchDrag = 0.8;
	static const float TouchMaxPush = 3.0;
	static const float TouchPress = 0.7;
	static const float TouchStableRadius = 0.5;
	static const float WindMaxBend = 0.6;
	static const float WindLeeShare = 0.25;
	static const float InertiaWetCling = 0.6;
	static const float WindInertiaMaxBend = 1.0;

	/**
	 * @brief World-space push of a shell layer away from, and along, the capsules touching the mesh.
	 * @details Each capsule bends fur within one fur length of its surface and pushes fur that is inside it back out. Capsule movement drags the fur along, so a stroke combs it.
	 *          The push grows with layer height squared so the root stays put, and is capped at TouchMaxPush. Near a capsule's axis, where the push direction is unstable, the sideways push fades out
	 *          and the layers flatten toward the root along the surface normal instead, so a deep press squashes the fur. Remembered dents arrive as capsules, flagged by TouchB.w, whose strength fades as the fur recovers.
	 * @param a_absolutePosition World position of the layer, including the camera offset.
	 * @param a_worldNormal World-space surface normal the layer grows along.
	 * @param a_length The fur's current length, wet fur included, which sets the width of the zone before contact.
	 * @param a_debug Receives the strongest live capsule influence in x, 1 in y when the layer is inside a capsule, and the strongest remembered dent's strength in z.
	 */
	float3 GetTouchDisplacement(bool previous, float3 a_absolutePosition, float3 a_worldNormal, float a_shell, float a_length, out float3 a_debug)
	{
		float3 total = 0.0;
		float press = 0.0;
		a_debug = 0.0;
		float3 displacement = 0.0;
		[branch] if ((previous ? Previous.TouchCount : Current.TouchCount) > 0.0)
		{
			float margin = max(a_length * TouchMarginScale, TouchMinMargin);
			[loop] for (uint index = 0; index < min(uint((previous ? Previous.TouchCount : Current.TouchCount)), 12u); ++index)
			{
				float3 pointA = (previous ? Previous.TouchA[index] : Current.TouchA[index]).xyz;
				float3 axis = (previous ? Previous.TouchB[index] : Current.TouchB[index]).xyz - pointA;
				float t = saturate(dot(a_absolutePosition - pointA, axis) / max(dot(axis, axis), 1e-4));
				float3 offset = a_absolutePosition - (pointA + axis * t);
				float radius = (previous ? Previous.TouchA[index] : Current.TouchA[index]).w;
				float distanceSquared = dot(offset, offset);
#	if !(CSX_PERF_REFERENCE_FLAGS & CSX_PERF_FUR_CONTACT_REJECT)
				float maximumReach = radius + margin;
				// Keep the contact boundary conservative through float rounding.
				[branch] if (distanceSquared > maximumReach * maximumReach * 1.000001) continue;
#	endif
				float distance = sqrt(distanceSquared);
				float3 direction = offset / max(distance, 1e-4);
				float strength = (previous ? Previous.TouchMove[index] : Current.TouchMove[index]).w;
				float reach = saturate((radius + margin - distance) / margin);
				float influence = reach * strength;
				float penetration = max(radius - distance, 0.0) * strength;
				bool remembered = (previous ? Previous.TouchB[index] : Current.TouchB[index]).w > 0.5;
				a_debug = float3(remembered ? a_debug.x : max(a_debug.x, influence), remembered ? a_debug.y : max(a_debug.y, step(0.0, radius - distance)), remembered && reach > 0.0 ? max(a_debug.z, strength) : a_debug.z);
				float stable = saturate(distance / max(radius * TouchStableRadius, 1e-3));
				total += direction * ((influence * a_length * TouchBend + penetration) * stable) + (previous ? Previous.TouchMove[index] : Current.TouchMove[index]).xyz * (influence * TouchDrag);
				press = max(press, influence);
			}
			total *= (previous ? Previous.TouchStrength : Current.TouchStrength);
			float magnitude = length(total);
			float3 push = total * (min(magnitude, TouchMaxPush) / max(magnitude, 1e-4)) * (a_shell * a_shell);
			displacement = push - a_worldNormal * (a_length * a_shell * press * TouchPress * saturate((previous ? Previous.TouchStrength : Current.TouchStrength)));
		}
		return displacement;
	}

	/**
	 * @brief World-space push of a shell layer by the wind sampled for the whole mesh.
	 * @details Bends quadratically with layer height, scales with wind speed squared, and is capped at WindMaxBend of the fur length so layers never separate.
	 *          Surfaces facing away from the wind keep WindLeeShare of the push.
	 */
	float3 GetWindDisplacement(bool previous, float3 a_worldNormal, float a_shell, float a_worldLength)
	{
		float3 displacement = 0.0;
		[branch] if (any((previous ? Previous.Wind : Current.Wind).xyz != 0.0))
		{
			float3 velocity = (previous ? Previous.Wind : Current.Wind).xyz;
			float speed = length(velocity);
			float3 direction = velocity / max(speed, 1e-4);
			float exposure = lerp(WindLeeShare, 1.0, saturate(-dot(a_worldNormal, direction)));
			float bend = saturate(speed * speed) * exposure * WindMaxBend;
			displacement = direction * (bend * a_shell * a_shell * a_worldLength);
		}
		return displacement;
	}

	/** @brief World-space lag of the fur tips behind the mesh's motion, bending quadratically with layer height; wet fur clings and lags less. */
	float3 GetInertiaDisplacement(bool previous, float a_shell, float a_wet)
	{
		return (previous ? Previous.Inertia : Current.Inertia) * (a_shell * a_shell * (1.0 - InertiaWetCling * saturate(a_wet)));
	}

	/** @brief Limits the combined wind and inertia push of a layer to WindInertiaMaxBend of the layer's own wet-shortened height in world units, so layers never separate. */
	float3 LimitBend(float3 a_bend, float a_shell, float a_wetLength, float a_worldLength)
	{
		float limit = WindInertiaMaxBend * a_worldLength * a_wetLength * a_shell * a_shell;
		float bendLength = length(a_bend);
		return bendLength > limit ? a_bend * (limit / bendLength) : a_bend;
	}

	/** @brief Shell layer of an instance; VR packs both eyes into consecutive instances, so the layer is the pair index. */
	uint GetShellIndex(uint instanceID)
	{
#	if defined(VR)
		return instanceID >> (StereoEnabled != 0.0 ? 1u : 0u);
#	else
		return instanceID;
#	endif
	}
#endif

	static const float WetClumpCells = 48.0;
	static const float WetClumpPull = 0.7;
	static const float WetDarkening = 0.5;
	static const float WetDroopGain = 1.5;
	static const float WetCollapse = 0.35;
	static const float TipShell = 0.999;

	/** @brief Centre of the clump a texture coordinate falls in; clumps are jittered cells of the shell texture. */
	float2 GetClumpCentre(float2 a_uv)
	{
		float2 cell = floor(a_uv * WetClumpCells);
		float2 hash = frac(sin(float2(dot(cell, float2(127.1, 311.7)), dot(cell, float2(269.5, 183.3)))) * 43758.5453);
		return (cell + lerp(0.2, 0.8, hash)) / WetClumpCells;
	}

	/** @brief Shell texture coordinate pulled toward its clump centre, more at the tip than at the root, so wet strands gather into wisps. */
	float2 GetClumpedUv(float2 a_uv, float a_shell, float a_wet)
	{
		float2 uv = a_uv;
		[branch] if (!(a_wet <= 0.0))
			uv = lerp(a_uv, GetClumpCentre(a_uv), saturate(a_wet * WetClumpPull * a_shell));
		return uv;
	}

	/** @brief Fur length scale of wet fur, which loses volume as it mats down. */
	float GetWetLength(float a_wet)
	{
		return 1.0 - WetCollapse * a_wet;
	}

	/** @brief Darkening of wet fur. */
	float GetWetDarkening(float a_wet)
	{
		return 1.0 - WetDarkening * a_wet;
	}

	/** @brief Droop scale of wet fur, which hangs heavier. */
	float GetWetDroop(float a_wet)
	{
		return 1.0 + WetDroopGain * a_wet;
	}

#if defined(VSHADER)
	/** Applies optional bend/contact and wet droop in world space; the shell root remains fixed. */
	float3 GetDisplacement(bool previous, float3 worldPosition, float3 normalVector, float shell, uint eyeIndex, out float3 debug)
	{
		float wetLength = GetWetLength((previous ? Previous.WetStrength : Current.WetStrength));
		float worldLength = (previous ? PreviousShape.x : Length) * length(normalVector);
		float droop = min((previous ? PreviousShape.z : Droop) * GetWetDroop((previous ? Previous.WetStrength : Current.WetStrength)) * shell * shell, worldLength * wetLength * shell);
		debug = 0.0;
		// Keep every return path defined through FXC's precise vertex calculations.
		float3 displacement = float3(0.0, 0.0, -droop);
		[branch] if ((previous ? Previous.TouchCount : Current.TouchCount) > 0.0 || any((previous ? Previous.Wind : Current.Wind).xyz != 0.0) || any((previous ? Previous.Inertia : Current.Inertia) != 0.0))
		{
			float scale = length(normalVector);
			float3 normal = normalVector / max(scale, 1e-6);
			float3 touch = GetTouchDisplacement(previous, worldPosition + (previous ? Previous.TouchEye[eyeIndex] : Current.TouchEye[eyeIndex]).xyz, normal, shell, worldLength * wetLength, debug);
			float3 bend = LimitBend(GetWindDisplacement(previous, normal, shell, worldLength) + GetInertiaDisplacement(previous, shell, (previous ? Previous.WetStrength : Current.WetStrength)), shell, wetLength, worldLength);
			displacement = displacement + bend + touch;
		}
		return displacement;
	}
#endif

	static const float TouchDebugEdge = 0.12;

	static const float TouchMemoryHueSpan = 0.66;

	/**
	 * @brief Debug tint for touched fur: white inside a live capsule, magenta along the edge of the touched zone, cyan to yellow with growing influence inside it.
	 *        Fur still remembering a press is a heat map from red for a fresh press through green to blue as it recovers. The alpha is the tint strength.
	 */
	float4 GetTouchDebugColor(float3 a_debug)
	{
		if (a_debug.y > 0.5)
			return float4(1.0, 1.0, 1.0, 0.85);
		if (a_debug.z > 0.0) {
			float hue = (1.0 - saturate(a_debug.z)) * TouchMemoryHueSpan;
			return float4(saturate(abs(frac(hue + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0), 0.85);
		}
		if (a_debug.x <= 0.0)
			return 0.0;
		if (a_debug.x < TouchDebugEdge)
			return float4(1.0, 0.0, 1.0, 0.9);
		return float4(lerp(float3(0.0, 1.0, 1.0), float3(1.0, 1.0, 0.0), a_debug.x), 0.6);
	}

	float GetShell(uint shellIndex, float shellCount)
	{
		return saturate((shellCount - float(shellIndex)) / max(shellCount, 1.0));
	}

#if defined(PSHADER)
	/** @brief Strand survival weight: distance and size thinning for every layer, and the fractional share of the tip layer. */
	float GetLayerWeight(float shell)
	{
		return Density * (shell >= TipShell ? TipWeight : 1.0);
	}
#endif

	float GetDarkening(float shell, float facing)
	{
		return lerp(1.0, lerp(RootDarkening, 1.0, shell), smoothstep(0.0, 0.5, facing));
	}
}

#endif  // __FUR_SHELLS_HLSLI__
