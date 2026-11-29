#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Skylighting/Skylighting.hlsli"

Texture2D<unorm float> srcOcclusionDepth : register(t0);
Texture2DArray<float4> ESRAMShadow : register(t3);
Texture2D<float> srcZenithDepth : register(t4);

struct DirectionalShadowLightData
{
	column_major float4x4 ShadowProj[2];
	column_major float4x4 InvShadowProj[2];
	float2 EndSplitDistances;
	float2 StartSplitDistances;
};
StructuredBuffer<DirectionalShadowLightData> DirectionalShadowLights : register(t2);

RWTexture3D<sh2> outProbeArray : register(u0);
RWTexture3D<uint> outAccumFramesArray : register(u1);
RWTexture3D<uint> outShadowBitmask : register(u2);
RWTexture3D<float> outShadowVisibility : register(u3);

SamplerComparisonState comparisonSampler : register(s0);

static const float3 noise3D[32] = {
	float3(0.247, -0.583, 0.891),
	float3(-0.672, 0.315, -0.428),
	float3(0.934, 0.762, -0.153),
	float3(-0.391, -0.847, 0.526),
	float3(0.618, 0.094, 0.739),
	float3(-0.825, -0.271, -0.683),
	float3(0.152, 0.968, 0.347),
	float3(0.503, -0.714, -0.592),
	float3(-0.436, 0.629, 0.814),
	float3(0.887, -0.198, 0.461),
	float3(-0.759, 0.852, -0.305),
	float3(0.321, -0.476, -0.921),
	float3(-0.094, 0.543, -0.768),
	float3(0.776, 0.418, 0.632),
	float3(-0.538, -0.695, 0.279),
	float3(0.649, -0.921, 0.186),
	float3(-0.913, 0.127, 0.574),
	float3(0.285, 0.806, -0.447),
	float3(0.471, -0.352, 0.698),
	float3(-0.627, -0.194, -0.856),
	float3(0.834, 0.591, -0.712),
	float3(-0.173, -0.968, -0.421),
	float3(0.562, 0.239, -0.785),
	float3(-0.745, 0.487, 0.316),
	float3(0.108, -0.631, 0.894),
	float3(0.926, -0.845, -0.267),
	float3(-0.384, 0.712, -0.539),
	float3(0.697, 0.163, 0.825),
	float3(-0.851, -0.429, 0.641),
	float3(0.214, 0.934, 0.372),
	float3(0.578, -0.762, -0.614),
	float3(-0.469, 0.381, 0.947)
};

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	const float fadeInThreshold = 15;
	const static sh2 unitSH = Skylighting::UNIT_SH;
	const SharedData::SkylightingSettings settings = SharedData::skylightingSettings;
	if (!Skylighting::IsEnabled(settings))
		return;

	const uint3 arrayDims = max(settings.ArrayDims.xyz, uint3(1, 1, 1));
	const float3 arrayDimsF = float3(arrayDims);
	uint sliceCount = max(1u, settings.ProbeUpdateSliceCount);
	uint probeSlice = settings.ProbeUpdateSliceStart + dtid.z;
	if (dtid.z >= sliceCount || probeSlice >= arrayDims.z || any(dtid.xy >= arrayDims.xy))
		return;

	uint3 probeTexID = uint3(dtid.xy, probeSlice);
	uint3 cellID = Skylighting::WrapProbeIndexOnce(probeTexID + arrayDims - settings.ArrayOrigin.xyz, arrayDims);
	int3 cellIDInt = int3(cellID);
	int3 validMin = max(0, settings.ValidMargin.xyz);
	int3 validMax = int3(arrayDims) - 1 + min(0, settings.ValidMargin.xyz);
	bool isValid = all(cellIDInt >= validMin) && all(cellIDInt <= validMax);  // check if the cell is newly added
	// Low eight bits retain SH accumulation; the next five advance shadow jitter per probe.
	uint probeUpdateState = isValid ? outAccumFramesArray[probeTexID] : 0;
	uint storedAccumFrames = probeUpdateState & 0xFFu;
	uint shadowSampleIndex = (probeUpdateState >> 8) & 31u;
	float3 cellCentreMS = float3(cellID) + 0.5 - arrayDimsF * 0.5;
	cellCentreMS = cellCentreMS / arrayDimsF * Skylighting::GetArraySize(settings) + settings.PosOffset.xyz;

	float3 cellCentreOS = mul(settings.OcclusionViewProj, float4(cellCentreMS, 1)).xyz;
	cellCentreOS.y = -cellCentreOS.y;
	float2 occlusionUV = cellCentreOS.xy * 0.5 + 0.5;

	if (settings.AccumulateOcclusion != 0 && all(occlusionUV > 0) && all(occlusionUV < 1)) {
		uint accumFrames = storedAccumFrames + 1;
		float visibility = srcOcclusionDepth.SampleCmpLevelZero(comparisonSampler, occlusionUV, cellCentreOS.z);

		sh2 occlusionSH = settings.OcclusionSHBasis4Pi * visibility;
		if (isValid) {
			float lerpFactor = rcp(accumFrames);
			sh2 prevProbeSH = unitSH;
			if (accumFrames > 1)
				prevProbeSH += (outProbeArray[probeTexID] - unitSH) * fadeInThreshold / min(fadeInThreshold, accumFrames - 1);  // inverse confidence
			occlusionSH = lerp(prevProbeSH, occlusionSH, lerpFactor);
		}
		occlusionSH = lerp(unitSH, occlusionSH, min(fadeInThreshold, accumFrames) / fadeInThreshold);  // confidence fade in

		outProbeArray[probeTexID] = occlusionSH;
		storedAccumFrames = min(accumFrames, 255u);
	} else if (!isValid) {
		outProbeArray[probeTexID] = unitSH;
	}

	uint bitmask = isValid ? outShadowBitmask[probeTexID] : 0xFFFFFFFFu;
	float shadowSample = 1.0;
	bool advanceShadowHistory = false;

	if (settings.ShadowDataAvailable != 0) {
		float4 cellCentreCS = mul(FrameBuffer::CameraViewProj[0], float4(cellCentreMS, 1));
		bool onScreen = false;
		if (cellCentreCS.w > 0) {
			float2 screenUV = (cellCentreCS.xy / cellCentreCS.w) * float2(0.5, -0.5) + 0.5;
			onScreen = all(screenUV > 0) && all(screenUV < 1);
		}

		if (onScreen) {
			float3 jitteredMS = cellCentreMS + noise3D[shadowSampleIndex] * 128;
			// Rejected jitter positions must not pin a boundary probe to one sample forever.
			shadowSampleIndex = (shadowSampleIndex + 1u) & 31u;
			float4 jitteredCS = mul(FrameBuffer::CameraViewProj[0], float4(jitteredMS, 1));

			if (jitteredCS.w > 0) {
				float ndcDepth = jitteredCS.z / jitteredCS.w;
				float linearDepth = SharedData::GetScreenDepth(ndcDepth);

				if (ndcDepth > 0 && ndcDepth < 1 && linearDepth > 0) {
					const float2 endSplitDistances = DirectionalShadowLights[0].EndSplitDistances;
					if (linearDepth >= endSplitDistances.y) {
						// The point is valid but beyond directional-shadow coverage.
						advanceShadowHistory = true;
					} else {
						float3 positionWS = jitteredMS + FrameBuffer::CameraPosAdjust[0].xyz;
						uint cascadeIndex = (linearDepth > endSplitDistances.x) ? 1u : 0u;
						float3 positionLS = mul(DirectionalShadowLights[0].ShadowProj[cascadeIndex], float4(positionWS, 1)).xyz;
						bool inCascade = all(positionLS.xy > 0) && all(positionLS.xy < 1) && positionLS.z > 0 && positionLS.z < 1;
						// Jitter can leave the near cascade's footprint while remaining inside the wider cascade.
						if (!inCascade && cascadeIndex == 0u) {
							cascadeIndex = 1u;
							positionLS = mul(DirectionalShadowLights[0].ShadowProj[1], float4(positionWS, 1)).xyz;
							inCascade = all(positionLS.xy > 0) && all(positionLS.xy < 1) && positionLS.z > 0 && positionLS.z < 1;
						}

						if (inCascade) {
							shadowSample = ESRAMShadow.SampleCmpLevelZero(comparisonSampler, float3(positionLS.xy, cascadeIndex), positionLS.z);

							float fade = saturate(linearDepth / endSplitDistances.y);
							float fadeFactor = 1.0 - pow(fade * fade, 8);
							shadowSample = lerp(1.0, shadowSample, fadeFactor);
							advanceShadowHistory = true;
						}
					}
				}
			}
		}
	}

	if (settings.ShadowDataAvailable == 0) {
		outShadowBitmask[probeTexID] = 0xFFFFFFFFu;
		outShadowVisibility[probeTexID] = 1.0;
	} else if (advanceShadowHistory) {
		// Every accepted sample retires the oldest bit, independent of update cadence.
		bitmask = (bitmask << 1) | (shadowSample > 0.5 ? 1u : 0u);
		outShadowBitmask[probeTexID] = bitmask;
		outShadowVisibility[probeTexID] = float(countbits(bitmask)) / 32.0;
	} else if (!isValid) {
		outShadowBitmask[probeTexID] = 0xFFFFFFFFu;
		outShadowVisibility[probeTexID] = 1.0;
	}
	uint roofCoverage = Skylighting::RoofCoverage::Classify(srcZenithDepth, cellCentreMS);
	outAccumFramesArray[probeTexID] = storedAccumFrames | (shadowSampleIndex << 8) | (roofCoverage << Skylighting::RoofCoverage::STATE_SHIFT);
}
