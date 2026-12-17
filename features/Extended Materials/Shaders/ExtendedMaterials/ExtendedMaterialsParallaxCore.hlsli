#ifndef EXTENDED_MATERIALS_PARALLAX_CORE_HLSLI
#define EXTENDED_MATERIALS_PARALLAX_CORE_HLSLI

#if !defined(LANDSCAPE)
float SampleMeshParallaxHeight(Texture2D<float4> tex, SamplerState samp, float2 uv, float mipLevel, uint channel, bool applyMeshTV, StochasticOffsets meshOffset)
{
#	if defined(TERRAIN_VARIATION)
	[branch] if (applyMeshTV) return StochasticHeightChannel(tex, samp, uv, mipLevel, channel, meshOffset);
	else
#	endif
		return tex.SampleLevel(samp, uv, mipLevel)[channel];
}
#endif

#if defined(LANDSCAPE)
float2 GetParallaxCoords(PS_INPUT input, float distance, float2 coords, float mipLevels[6], float maxTexDim, float3 viewDir, float3x3 tbn, float noise, DisplacementParams params[6],
	StochasticOffsets sharedOffset,
	out float pixelOffset,
	out float weights[6], float geometryHeight = 0.0)
#else
float2 GetParallaxCoords(float distance, float2 coords, float mipLevel, float3 viewDir, float3x3 tbn, float noise, Texture2D<float4> tex, SamplerState texSampler, uint channel, DisplacementParams params, bool applyMeshTV, StochasticOffsets meshOffset, out float pixelOffset)
#endif
{
	pixelOffset = 0.0;
	const float strength = SharedData::extendedMaterialSettings.ParallaxStrength;
#if defined(LANDSCAPE)
	maxTexDim = maxTexDim;
#endif
	float3 viewDirTS = normalize(mul(tbn, viewDir));
#if defined(LANDSCAPE)
	viewDirTS.xy /= viewDirTS.z * 0.7 + 0.3 + params[0].FlattenAmount;
#else
	viewDirTS.xy /= viewDirTS.z * 0.7 + 0.3 + params.FlattenAmount;
#endif
	float nearBlendToFar = GetParallaxDistanceBlend(distance);

#if defined(LANDSCAPE)
	float blendFactor = SharedData::extendedMaterialSettings.EnableHeightBlending ? sqrt(saturate(1 - nearBlendToFar)) : 0;
	float4 w1 = lerp(input.LandBlendWeights1, smoothstep(0, 1, input.LandBlendWeights1), blendFactor);
	float2 w2 = lerp(input.LandBlendWeights2.xy, smoothstep(0, 1, input.LandBlendWeights2.xy), blendFactor);
#	if defined(TRUE_PBR)
	float scale = max(params[0].HeightScale * w1.x, max(params[1].HeightScale * w1.y, max(params[2].HeightScale * w1.z, max(params[3].HeightScale * w1.w, max(params[4].HeightScale * w2.x, params[5].HeightScale * w2.y)))));
	float scalercp = rcp(max(scale, 1e-4));
	float maxHeight = 0.1 * scale;
#	else
	float scale = 1;
	float maxHeight = 0.1 * scale;
#	endif
#else
	float scale = params.HeightScale;
	float maxHeight = 0.1 * scale;
#endif
	// Scale ray travel independently of the heights used to blend terrain layers.
	maxHeight *= strength;
	float minHeight = maxHeight * 0.5;

	float2 resultCoords = coords;

#if defined(LANDSCAPE)
	if (strength > 0.0 && nearBlendToFar < 1.0) {
#else
#	if defined(TRUE_PBR)
	if (strength > 0.0 && ((PBRFlags & PBR::Flags::InterlayerParallax) != 0 || nearBlendToFar < 1.0))
#	else
	if (strength > 0.0 && nearBlendToFar < 1.0)
#	endif
	{
#endif
#if defined(LANDSCAPE)
		uint numSteps = (uint)((max(6, scale * 8) * (1.0 - nearBlendToFar)) + 0.5);
		numSteps = (uint)clamp((numSteps + 3u) & ~0x03u, 4, max(8, scale * 8));
#else
		const float maxSteps = 16;
		uint numSteps = (uint)((maxSteps * (1.0 - nearBlendToFar)) + 0.5);
		numSteps = (uint)clamp((numSteps + 3u) & ~0x03u, 4, max(6, scale * maxSteps));
#endif

		float stepSize = rcp(numSteps);
		stepSize += (noise * 2.0 - 1.0) * stepSize * stepSize;

		float2 offsetPerStep = viewDirTS.xy * float2(maxHeight, maxHeight) * stepSize.xx;
		float2 prevOffset = viewDirTS.xy * float2(minHeight, minHeight) + coords.xy;
#if defined(LANDSCAPE)
		prevOffset -= viewDirTS.xy * geometryHeight;
#endif

		float prevBound = 1.0;
		float prevHeight = 1.0;

		float2 pt1 = 0;
		float2 pt2 = 0;

		uint numStepsTemp = numSteps;
		bool contactRefinement = false;

		[loop] while (numSteps > 0)
		{
			float4 currentOffset[2];
			currentOffset[0] = prevOffset.xyxy - float4(1, 1, 2, 2) * offsetPerStep.xyxy;
			currentOffset[1] = prevOffset.xyxy - float4(3, 3, 4, 4) * offsetPerStep.xyxy;
			float4 currentBound = prevBound.xxxx - float4(1, 2, 3, 4) * stepSize;

			float4 currHeight;
#if defined(LANDSCAPE)
#	if defined(TRUE_PBR)
			currHeight = GetTerrainHeightQuadRayMarch(noise, input, currentOffset[0].xy, currentOffset[0].zw, currentOffset[1].xy, currentOffset[1].zw, mipLevels, params, blendFactor, w1, w2, sharedOffset, weights) * scalercp + 0.5;
#	else
			currHeight = GetTerrainHeightQuadRayMarch(noise, input, currentOffset[0].xy, currentOffset[0].zw, currentOffset[1].xy, currentOffset[1].zw, mipLevels, params, blendFactor, w1, w2, sharedOffset, weights) + 0.5;
#	endif
#else
			currHeight.x = SampleMeshParallaxHeight(tex, texSampler, currentOffset[0].xy, mipLevel, channel, applyMeshTV, meshOffset);
			currHeight.y = SampleMeshParallaxHeight(tex, texSampler, currentOffset[0].zw, mipLevel, channel, applyMeshTV, meshOffset);
			currHeight.z = SampleMeshParallaxHeight(tex, texSampler, currentOffset[1].xy, mipLevel, channel, applyMeshTV, meshOffset);
			currHeight.w = SampleMeshParallaxHeight(tex, texSampler, currentOffset[1].zw, mipLevel, channel, applyMeshTV, meshOffset);

			currHeight = AdjustDisplacementNormalized(currHeight, params);
#endif

			bool4 testResult = currHeight >= currentBound;
			[branch] if (any(testResult))
			{
				float2 outOffset = 0;
				[flatten] if (testResult.w)
				{
					outOffset = currentOffset[1].xy;
					pt1 = float2(currentBound.w, currHeight.w);
					pt2 = float2(currentBound.z, currHeight.z);
				}
				[flatten] if (testResult.z)
				{
					outOffset = currentOffset[0].zw;
					pt1 = float2(currentBound.z, currHeight.z);
					pt2 = float2(currentBound.y, currHeight.y);
				}
				[flatten] if (testResult.y)
				{
					outOffset = currentOffset[0].xy;
					pt1 = float2(currentBound.y, currHeight.y);
					pt2 = float2(currentBound.x, currHeight.x);
				}
				[flatten] if (testResult.x)
				{
					outOffset = prevOffset;
					pt1 = float2(currentBound.x, currHeight.x);
					pt2 = float2(prevBound, prevHeight);
				}
				if (contactRefinement) {
					break;
				} else {
					contactRefinement = true;
					prevOffset = outOffset;
					prevBound = pt2.x;
					prevHeight = pt2.y;
					numSteps = numStepsTemp;
					stepSize /= (float)numSteps;
					offsetPerStep /= (float)numSteps;
					continue;
				}
			}

			prevOffset = currentOffset[1].zw;
			prevBound = currentBound.w;
			prevHeight = currHeight.w;
			numSteps -= 4;
		}

		float delta2 = pt2.x - pt2.y;
		float delta1 = pt1.x - pt1.y;
		float denominator = delta2 - delta1;

		float parallaxAmount = 0.0;
		[flatten] if (denominator == 0.0)
		{
			parallaxAmount = 0.0;
		}
		else
		{
			parallaxAmount = (pt1.x * delta2 - pt2.x * delta1) / denominator;
		}

#if defined(TRUE_PBR)
		if ((PBRFlags & PBR::Flags::InterlayerParallax) != 0)
			nearBlendToFar = 0;
		else
#endif
			nearBlendToFar *= nearBlendToFar;
		float offset = (1.0 - parallaxAmount) * -maxHeight + minHeight;
#if defined(LANDSCAPE)
		offset -= geometryHeight;
#endif
		pixelOffset = saturate(lerp(parallaxAmount, 0.5, nearBlendToFar));
		resultCoords = lerp(viewDirTS.xy * offset + coords.xy, coords, nearBlendToFar);
	} else {
#if defined(LANDSCAPE)
		weights[0] = input.LandBlendWeights1.x;
		weights[1] = input.LandBlendWeights1.y;
		weights[2] = input.LandBlendWeights1.z;
		weights[3] = input.LandBlendWeights1.w;
		weights[4] = input.LandBlendWeights2.x;
		weights[5] = input.LandBlendWeights2.y;
#endif
		pixelOffset = 0.0;
	}

	return resultCoords;
}

#if !defined(LANDSCAPE)
// https://advances.realtimerendering.com/s2006/Tatarchuk-POM.pdf
float GetParallaxSoftShadowMultiplier(float2 coords, float mipLevel, float3 L, float sh0, Texture2D<float4> tex, SamplerState texSampler, uint channel, float quality, float noise, DisplacementParams params, bool applyMeshTV, StochasticOffsets meshOffset, float shadowFade = 1.0)
{
	float result = 1.0;
	[branch] if (shadowFade > 0.0 && quality > 0.0 && SharedData::extendedMaterialSettings.ParallaxStrength > 0.0)
	{
		sh0 = AdjustDisplacementNormalized(sh0, params);
		uint tapCount = ParallaxShadowTapCount(quality);
		float shadowStrength = ShadowIntensity * (4.0 / tapCount);
		float2 rayDir = L.xy * ParallaxShadowRayScale * params.HeightScale * SharedData::extendedMaterialSettings.ParallaxStrength;
		float4 multipliers = rcp((float4(1, 2, 3, 4) + noise));
		float4 sh = sh0.xxxx;
		sh.x = AdjustDisplacementNormalized(SampleMeshParallaxHeight(tex, texSampler, coords + rayDir * multipliers.x, mipLevel, channel, applyMeshTV, meshOffset), params);
		if (quality > 0.25)
			sh.y = AdjustDisplacementNormalized(SampleMeshParallaxHeight(tex, texSampler, coords + rayDir * multipliers.y, mipLevel, channel, applyMeshTV, meshOffset), params);
		if (quality > 0.5)
			sh.z = AdjustDisplacementNormalized(SampleMeshParallaxHeight(tex, texSampler, coords + rayDir * multipliers.z, mipLevel, channel, applyMeshTV, meshOffset), params);
		if (quality > 0.75)
			sh.w = AdjustDisplacementNormalized(SampleMeshParallaxHeight(tex, texSampler, coords + rayDir * multipliers.w, mipLevel, channel, applyMeshTV, meshOffset), params);
		result = lerp(1.0, 1.0 - saturate(dot(max(0, sh - sh0), shadowStrength)), shadowFade);
	}
	return result;
}

#endif

#endif  // EXTENDED_MATERIALS_PARALLAX_CORE_HLSLI
