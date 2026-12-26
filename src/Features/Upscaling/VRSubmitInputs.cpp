#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "GpuPass.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>

using namespace UpscalingDetail;

bool Upscaling::EncodeSubmitStageVRInputs(ID3D11Resource* colorSource, ID3D11Resource* motionVectors, ID3D11Resource* depthSource,
	uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool copyDepthInput, bool allowFoveatedRegionEncode, bool* encodedFoveatedRegions, uint32_t contractGeneration, uint32_t eyeMask)
{
	InvalidatePreparedEyeInputs();
	if (encodedFoveatedRegions)
		*encodedFoveatedRegions = false;
	eyeMask &= 0x3u;
	if (!globals::game::isVR || !colorSource || !motionVectors || !depthSource || !inputWidthPerEye || !inputHeight || !outputWidthPerEye || !outputHeight)
		return false;
	if (eyeMask == 0)
		return false;
	const auto inputStereoLayout = ResolveVRSideBySideStereoLayout(inputWidthPerEye, inputHeight);
	if (!inputStereoLayout.IsValid())
		return false;

	auto state = globals::state;
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!state || !renderer || !context || !globals::deferred || !upscalingDataCB || !reactiveMaskTexture || !transparencyCompositionMaskTexture)
		return false;

	// Any attempted producer write retires cached outputs that referenced the
	// previous contents, even when a later shader/resource step fails.
	submitStagePreparedEyeMask = 0;
	submitStagePreparedInputProof = {};
	submitStagePreparedColorSourceOwner = nullptr;
	submitStagePreparedDepthSourceOwner = nullptr;
	submitStagePreparedMotionVectorSourceOwner = nullptr;
	submitStageCurrentEyePreparedInputs.Invalidate(eyeMask);
	submitStageRuntimeFSRStereoState = {};
	for (uint32_t eye = 0; eye < 2; ++eye) {
		if ((eyeMask & (1u << eye)) == 0)
			continue;
		submitStageVendorEyeState[eye] = {};
		submitStageFoveatedCenterState[eye] = {};
		submitStageCurrentEyeSourceOwners[eye] = {};
	}

	if (!reactiveMaskTexture->resource || !reactiveMaskTexture->uav ||
		!transparencyCompositionMaskTexture->resource || !transparencyCompositionMaskTexture->uav)
		return false;

	auto& temporalAAMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kTEMPORAL_AA_MASK];
	auto& normals = renderer->GetRuntimeData().renderTargets[globals::deferred->forwardRenderTargets[2]];
	auto& sourceMotionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];

	if (!IsVRDepthEncodeSourceValid(REX::W32::AsReal(depth.depthSRV), depthSource, inputStereoLayout.width, inputStereoLayout.height))
		return false;

	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	ID3D11ComputeShader* encodeShader = nullptr;
	static bool loggedEncodeShaderFailure = false;
	try {
		encodeShader = GetEncodeTexturesCS();
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedEncodeShaderFailure,
			"[Upscaling] Submit-stage vendor upscaling failed to create encode shader",
			e);
		MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage encode shader creation");
		return false;
	} catch (...) {
		LogWarnOnce(
			loggedEncodeShaderFailure,
			"[Upscaling] Submit-stage vendor upscaling failed to create encode shader");
		MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage encode shader creation");
		return false;
	}
	if (!temporalAAMask.SRV || !normals.SRV || !sourceMotionVector.SRV || !depth.depthSRV || !encodeShader)
		return false;
	UpscalingTextures::VRInputSourceDescriptions sourceDescriptions;
	if (!sourceDescriptions.Capture(colorSource, motionVectors, reactiveMaskTexture->resource.get(), transparencyCompositionMaskTexture->resource.get()))
		return false;
	if (ShouldDeferVRVendorLifecycleMutation() &&
		!AreActiveVRIntermediateTexturesCompatible(
			upscaleMethod,
			inputWidthPerEye,
			inputHeight,
			outputWidthPerEye,
			outputHeight,
			colorSource,
			motionVectors,
			reactiveMaskTexture->resource.get(),
			transparencyCompositionMaskTexture->resource.get(),
			contractGeneration, &sourceDescriptions)) {
		return false;
	}

	try {
		EnsureVRIntermediateTextures(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight,
			colorSource, motionVectors, reactiveMaskTexture->resource.get(), transparencyCompositionMaskTexture->resource.get(), contractGeneration, &sourceDescriptions);
	} catch (const std::exception& e) {
		logger::warn("[Upscaling] Submit-stage vendor upscaling failed to create intermediates: {}", e.what());
		MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage intermediate creation");
		return false;
	} catch (...) {
		logger::warn("[Upscaling] Submit-stage vendor upscaling failed to create intermediates.");
		MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage intermediate creation");
		return false;
	}

	if (HasQuarantinedVRGuideInputs())
		return false;

	for (uint32_t eye = 0; eye < 2; ++eye) {
		if ((eyeMask & (1u << eye)) == 0)
			continue;
		if (((copyDepthInput || upscaleMethod == UpscaleMethod::kDLSS) &&
				!IsVRDepthEncodeTargetValid(vrIntermediateDepth[eye].get(), inputWidthPerEye, inputHeight)) ||
			(upscaleMethod == UpscaleMethod::kFSR && !IsVRDepthEncodeTargetValid(vrIntermediateLinearDepth[eye].get(), inputWidthPerEye, inputHeight)) ||
			!vrIntermediateMotionVectors[eye] || !vrIntermediateMotionVectors[eye]->uav ||
			!vrIntermediateReactiveMask[eye] || !vrIntermediateReactiveMask[eye]->uav ||
			!vrIntermediateTransparencyMask[eye] || !vrIntermediateTransparencyMask[eye]->uav) {
			return false;
		}
	}

	const bool annotateEncode = state->frameAnnotations;
	if (annotateEncode)
		state->BeginPerfEvent("VR Render Scale Mode Encode Inputs");
	auto encodePerfEvent = ScopeExit([&]() {
		if (annotateEncode)
			state->EndPerfEvent();
	});

	static bool loggedEncodeDispatchFailure = false;
	try {
		ID3D11ShaderResourceView* views[4] = { REX::W32::AsReal(temporalAAMask.SRV), REX::W32::AsReal(normals.SRV), REX::W32::AsReal(sourceMotionVector.SRV), REX::W32::AsReal(depth.depthSRV) };
		context->CSSetShaderResources(0, ARRAYSIZE(views), views);

		auto upscalingBuffer = upscalingDataCB->CB();
		context->CSSetConstantBuffers(0, 1, &upscalingBuffer);
		context->CSSetShader(encodeShader, nullptr, 0);

		const float2 renderSize = { static_cast<float>(inputStereoLayout.width), static_cast<float>(inputStereoLayout.height) };

		auto dispatchEyeEncode = [&](uint32_t eye, uint32_t inputMinX, uint32_t inputMinY, uint32_t inputMaxX, uint32_t inputMaxY) -> bool {
			if (eye >= 2 || inputMaxX <= inputMinX || inputMaxY <= inputMinY)
				return false;
			const auto& sourceEyeRegion = inputStereoLayout.eyes[eye];

			inputMinX = std::min(inputMinX, inputWidthPerEye);
			inputMinY = std::min(inputMinY, inputHeight);
			inputMaxX = std::min(inputMaxX, inputWidthPerEye);
			inputMaxY = std::min(inputMaxY, inputHeight);
			if (inputMaxX <= inputMinX || inputMaxY <= inputMinY)
				return false;

			const uint32_t dispatchWidth = inputMaxX - inputMinX;
			const uint32_t dispatchHeight = inputMaxY - inputMinY;
			UpscalingDataCB upscalingData{};
			upscalingData.dispatchDim = { static_cast<float>(dispatchWidth), static_cast<float>(dispatchHeight) };
			upscalingData.trueSamplingDim = renderSize;
			upscalingData.invTrueSamplingDim = { renderSize.x > 0.0f ? 1.0f / renderSize.x : 0.0f, renderSize.y > 0.0f ? 1.0f / renderSize.y : 0.0f };
			upscalingData.seamCenterX = renderSize.x * 0.5f;
			upscalingData.seamHalfWidthPx = 2.0f;
			upscalingData.maskDepthThreshold = 1e-6f;
			upscalingData.vrSeamHardening = 1.0f;
			upscalingData.sourceOffset = { static_cast<float>(sourceEyeRegion.minX + inputMinX), static_cast<float>(inputMinY) };
			upscalingData.outputOffset = { static_cast<float>(inputMinX), static_cast<float>(inputMinY) };
			upscalingData.sourceSamplingXBounds = { static_cast<float>(sourceEyeRegion.minX), static_cast<float>(sourceEyeRegion.MaxX()) };
			upscalingDataCB->Update(upscalingData);

			ID3D11UnorderedAccessView* uavs[4] = {
				vrIntermediateReactiveMask[eye]->uav.get(),
				vrIntermediateTransparencyMask[eye]->uav.get(),
				vrIntermediateMotionVectors[eye]->uav.get(),
				upscaleMethod == UpscaleMethod::kFSR  ? vrIntermediateLinearDepth[eye]->uav.get() :
				upscaleMethod == UpscaleMethod::kDLSS ? vrIntermediateDepth[eye]->uav.get() :
														nullptr
			};
			context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
			context->Dispatch((dispatchWidth + 7u) >> 3, (dispatchHeight + 7u) >> 3, 1);
#ifdef DEVBENCH_BRIDGE_ENABLED
			VRRenderScaleDevBenchBridge::RecordSubmitFreshnessWork(
				VRRenderScaleDevBenchBridge::SubmitFreshnessWork::GuideEncodeEyes,
				static_cast<uint32_t>(upscaleMethod));
#endif

			if (copyDepthInput && upscaleMethod == UpscaleMethod::kFSR) {
				// The source is a typed UAV output, so release its write binding before copying.
				ID3D11UnorderedAccessView* nullDepthUAV = nullptr;
				context->CSSetUnorderedAccessViews(3, 1, &nullDepthUAV, nullptr);
				D3D11_BOX depthBox{ inputMinX, inputMinY, 0, inputMaxX, inputMaxY, 1 };
				context->CopySubresourceRegion(vrIntermediateDepth[eye]->resource.get(), 0, inputMinX, inputMinY, 0,
					vrIntermediateLinearDepth[eye]->resource.get(), 0, &depthBox);
			}
			return true;
		};

		auto dispatchFullEyes = [&]() -> bool {
			bool allDispatched = true;
			for (uint32_t eye = 0; eye < 2; ++eye) {
				if ((eyeMask & (1u << eye)) == 0)
					continue;
				allDispatched = dispatchEyeEncode(eye, 0, 0, inputWidthPerEye, inputHeight) && allDispatched;
			}
			return allDispatched;
		};

		bool dispatchedRegionEncode = false;
		if (allowFoveatedRegionEncode) {
			const bool usePeripheryTAAProfile = IsPeripheryTAAEnabled(upscaleMethod);
			const bool usePeripheryTAAPath = IsPeripheryTAAPathActive(upscaleMethod);
			std::array<FoveatedEncodeRegion, 2> regions{};
			if (GetFoveatedEncodeRegions(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight, upscaleMethod, usePeripheryTAAProfile, usePeripheryTAAPath, regions)) {
				CS_GPU_PASS("FoveatedRender::EncodeUpscalingTextures");
				bool allDispatched = true;
				for (uint32_t eye = 0; eye < 2; ++eye) {
					if ((eyeMask & (1u << eye)) == 0)
						continue;
					allDispatched = dispatchEyeEncode(eye, regions[eye].minX, regions[eye].minY, regions[eye].maxX, regions[eye].maxY) && allDispatched;
				}
				dispatchedRegionEncode = allDispatched;
				if (encodedFoveatedRegions)
					*encodedFoveatedRegions = dispatchedRegionEncode;
			}
		}

		const bool encodeSucceeded = dispatchedRegionEncode || dispatchFullEyes();

		ID3D11ShaderResourceView* nullSRV[4] = { nullptr, nullptr, nullptr, nullptr };
		context->CSSetShaderResources(0, ARRAYSIZE(nullSRV), nullSRV);

		ID3D11UnorderedAccessView* nullUAV[4] = { nullptr, nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUAV), nullUAV, nullptr);

		ID3D11Buffer* nullBuffer = nullptr;
		context->CSSetConstantBuffers(0, 1, &nullBuffer);
		context->CSSetShader(nullptr, nullptr, 0);

		if (!encodeSucceeded)
			return false;
	} catch (const std::exception& e) {
		UnbindUpscalingResources();
		LogWarnOnce(
			loggedEncodeDispatchFailure,
			"[Upscaling] Submit-stage vendor input encode threw; using vanilla presentation for this frame",
			e);
		MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage input encode");
		return false;
	} catch (...) {
		UnbindUpscalingResources();
		LogWarnOnce(
			loggedEncodeDispatchFailure,
			"[Upscaling] Submit-stage vendor input encode threw; using vanilla presentation for this frame");
		MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage input encode");
		return false;
	}

	if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage input encode"))
		return false;

	return true;
}

bool Upscaling::DispatchSubmitStageColorRegion(
	ID3D11ShaderResourceView* sourceSRV,
	ID3D11UnorderedAccessView* outputUAV,
	uint32_t sourceTextureWidth,
	uint32_t sourceTextureHeight,
	uint32_t sourceOffsetX,
	uint32_t sourceOffsetY,
	uint32_t inputWidth,
	uint32_t inputHeight,
	uint32_t outputWidth,
	uint32_t outputHeight,
	uint32_t outputOffsetX,
	uint32_t outputOffsetY,
	const char* perfLabel)
{
	if (!sourceSRV || !outputUAV || !sourceTextureWidth || !sourceTextureHeight ||
		!inputWidth || !inputHeight || !outputWidth || !outputHeight ||
		sourceOffsetX >= sourceTextureWidth || sourceOffsetY >= sourceTextureHeight ||
		inputWidth > sourceTextureWidth - sourceOffsetX ||
		inputHeight > sourceTextureHeight - sourceOffsetY)
		return false;
	Microsoft::WRL::ComPtr<ID3D11Resource> outputResource;
	outputUAV->GetResource(&outputResource);
	Microsoft::WRL::ComPtr<ID3D11Texture2D> outputTexture;
	D3D11_TEXTURE2D_DESC outputDesc{};
	if (!outputResource || FAILED(outputResource.As(&outputTexture)) ||
		!outputTexture) {
		return false;
	}
	outputTexture->GetDesc(&outputDesc);
	if (outputOffsetX >= outputDesc.Width ||
		outputOffsetY >= outputDesc.Height ||
		outputWidth > outputDesc.Width - outputOffsetX ||
		outputHeight > outputDesc.Height - outputOffsetY) {
		return false;
	}
	if (IsSubmitStageDeviceLost())
		return false;

	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!context || !deferred || !deferred->linearSampler || !dynamicResolutionStretchCB)
		return false;

	ID3D11ComputeShader* stretchCS = nullptr;
	static bool loggedStretchShaderFailure = false;
	try {
		stretchCS = GetSubmitStageStretchCS();
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedStretchShaderFailure,
			"[Upscaling] Submit-stage color transform shader is unavailable",
			e);
		if (MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage color transform shader creation"))
			return false;
	} catch (...) {
		LogWarnOnce(
			loggedStretchShaderFailure,
			"[Upscaling] Submit-stage color transform shader is unavailable");
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage color transform shader creation"))
			return false;
	}
	if (!stretchCS)
		return false;

	ID3D11ComputeShader* previousCS = nullptr;
	std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES>
		previousCSClassInstances{};
	UINT previousCSClassInstanceCount = static_cast<UINT>(
		previousCSClassInstances.size());
	ID3D11ShaderResourceView* previousSRV = nullptr;
	ID3D11UnorderedAccessView* previousUAV = nullptr;
	ID3D11Buffer* previousCB = nullptr;
	ID3D11SamplerState* previousSampler = nullptr;

	context->CSGetShader(
		&previousCS, previousCSClassInstances.data(),
		&previousCSClassInstanceCount);
	context->CSGetShaderResources(0, 1, &previousSRV);
	context->CSGetUnorderedAccessViews(0, 1, &previousUAV);
	context->CSGetConstantBuffers(0, 1, &previousCB);
	context->CSGetSamplers(0, 1, &previousSampler);

	auto restoreStretchState = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
		ID3D11UnorderedAccessView* nullUAV[1] = { nullptr };
		ID3D11Buffer* nullCB[1] = { nullptr };
		ID3D11SamplerState* nullSampler[1] = { nullptr };
		context->CSSetShaderResources(0, 1, nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, nullCB);
		context->CSSetSamplers(0, 1, nullSampler);

		context->CSSetShader(
			previousCS, previousCSClassInstances.data(),
			previousCSClassInstanceCount);
		context->CSSetShaderResources(0, 1, &previousSRV);
		context->CSSetUnorderedAccessViews(0, 1, &previousUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, &previousCB);
		context->CSSetSamplers(0, 1, &previousSampler);

		if (previousCS)
			previousCS->Release();
		for (UINT index = 0; index < previousCSClassInstanceCount; ++index) {
			if (previousCSClassInstances[index])
				previousCSClassInstances[index]->Release();
		}
		if (previousSRV)
			previousSRV->Release();
		if (previousUAV)
			previousUAV->Release();
		if (previousCB)
			previousCB->Release();
		if (previousSampler)
			previousSampler->Release();
	});

	static bool loggedStretchDispatchFailure = false;
	try {
		DynamicResolutionStretchCB stretchData{};
		stretchData.inputSize = { static_cast<float>(inputWidth), static_cast<float>(inputHeight) };
		stretchData.outputSize = { static_cast<float>(outputWidth), static_cast<float>(outputHeight) };
		stretchData.sourceTextureSize = {
			static_cast<float>(sourceTextureWidth),
			static_cast<float>(sourceTextureHeight)
		};
		stretchData.sourceOffset = {
			static_cast<float>(sourceOffsetX),
			static_cast<float>(sourceOffsetY)
		};
		stretchData.outputOffset = {
			static_cast<float>(outputOffsetX),
			static_cast<float>(outputOffsetY)
		};
		dynamicResolutionStretchCB->Update(stretchData);

		ID3D11Buffer* stretchBuffer = dynamicResolutionStretchCB->CB();
		ID3D11SamplerState* sampler = deferred->linearSampler;

		context->CSSetShader(stretchCS, nullptr, 0);
		context->CSSetShaderResources(0, 1, &sourceSRV);
		context->CSSetUnorderedAccessViews(0, 1, &outputUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, &stretchBuffer);
		context->CSSetSamplers(0, 1, &sampler);

		auto state = globals::state;
		bool perfEventActive = false;
		if (state && state->frameAnnotations && perfLabel) {
			state->BeginPerfEvent(perfLabel);
			perfEventActive = true;
		}
		auto perfEventGuard = ScopeExit([&]() {
			if (perfEventActive && state && state->frameAnnotations)
				state->EndPerfEvent();
		});
		context->Dispatch((outputWidth + 7u) >> 3, (outputHeight + 7u) >> 3, 1);
		if (perfEventActive && state && state->frameAnnotations) {
			state->EndPerfEvent();
			perfEventActive = false;
		}
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedStretchDispatchFailure,
			"[Upscaling] Submit-stage color transform dispatch threw",
			e);
		MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage color transform");
		return false;
	} catch (...) {
		LogWarnOnce(
			loggedStretchDispatchFailure,
			"[Upscaling] Submit-stage color transform dispatch threw");
		MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage color transform");
		return false;
	}

	return true;
}

bool Upscaling::StretchSubmitStageEyeOutput(
	uint32_t eyeIndex,
	uint32_t inputWidth,
	uint32_t inputHeight,
	uint32_t outputWidth,
	uint32_t outputHeight)
{
	if (eyeIndex >= 2 || !inputWidth || !inputHeight || !outputWidth ||
		!outputHeight || IsSubmitStageDeviceLost()) {
		return false;
	}
	if (!vrIntermediateColorIn[eyeIndex] ||
		!vrIntermediateColorIn[eyeIndex]->resource ||
		!vrIntermediateColorIn[eyeIndex]->srv ||
		!vrIntermediateColorOut[eyeIndex] ||
		!vrIntermediateColorOut[eyeIndex]->resource ||
		!vrIntermediateColorOut[eyeIndex]->uav) {
		return false;
	}

	if (DispatchSubmitStageColorRegion(
			vrIntermediateColorIn[eyeIndex]->srv.get(),
			vrIntermediateColorOut[eyeIndex]->uav.get(),
			vrIntermediateColorIn[eyeIndex]->desc.Width,
			vrIntermediateColorIn[eyeIndex]->desc.Height,
			0u, 0u, inputWidth, inputHeight, outputWidth, outputHeight,
			0u, 0u,
			"VR Render Scale Mode Stretch Fallback")) {
		return true;
	}
	if (IsSubmitStageDeviceLost())
		return false;

	if (ShouldReuseOrdinarySaveResources())
		return false;

	auto* context = globals::d3d::context;
	if (!context)
		return false;
	float clearColor[4] = {};
	context->ClearUnorderedAccessViewFloat(
		vrIntermediateColorOut[eyeIndex]->uav.get(), clearColor);

	D3D11_TEXTURE2D_DESC inputDesc{};
	D3D11_TEXTURE2D_DESC outputDesc{};
	if (TryGetTexture2DDesc(
			vrIntermediateColorIn[eyeIndex]->resource.get(), inputDesc) &&
		TryGetTexture2DDesc(
			vrIntermediateColorOut[eyeIndex]->resource.get(), outputDesc) &&
		inputDesc.Format == outputDesc.Format) {
		const D3D11_BOX copyBox{
			0u, 0u, 0u,
			std::min(inputWidth, outputWidth),
			std::min(inputHeight, outputHeight),
			1u
		};
		context->CopySubresourceRegion(
			vrIntermediateColorOut[eyeIndex]->resource.get(), 0, 0, 0, 0,
			vrIntermediateColorIn[eyeIndex]->resource.get(), 0, &copyBox);
	}

	static bool loggedEmergencyFallback[2] = {};
	if (!loggedEmergencyFallback[eyeIndex]) {
		logger::warn(
			"[Upscaling] Submit-stage fallback shader unavailable for eye {}; returning a full-size emergency fallback texture.",
			eyeIndex);
		loggedEmergencyFallback[eyeIndex] = true;
	}
	return true;
}
