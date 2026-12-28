#include "Deferred.h"
#include "Features/FoveatedCommon.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/ProviderSelection.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/Foveation/ExteriorBands.h"
#include "Features/Upscaling/TextureExtent.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "GpuPass.h"
#include "Menu.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/NormalizedCoordinates.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <limits>
#include <optional>
#include <string>
#include <utility>

using namespace UpscalingDetail;

bool Upscaling::DispatchFoveatedPeripheryPass(ID3D11ShaderResourceView* sourceSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t sourceWidth, uint32_t sourceHeight, uint32_t outputWidth, uint32_t outputHeight, uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight, float centerScale, float centerHorizontalScale, bool keepBindingsBound, float sourceScaleX, float sourceScaleY, float sourceOffsetX, float sourceOffsetY, float centerOffsetX, float centerOffsetY, bool visualizeMask, uint32_t eyeIndex)
{
	auto* peripheryCS = GetFoveatedPeripheryCS();
	if (!peripheryCS || !sourceSRV || !sourceWidth || !sourceHeight || !outputUAV || !foveatedPeripheryCB || (visualizeMask && eyeIndex >= 2))
		return false;
	if (!dispatchWidth || !dispatchHeight)
		return false;

	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!context || !deferred || !deferred->linearSampler)
		return false;
	if (outputOffsetX >= outputWidth || outputOffsetY >= outputHeight)
		return false;
	dispatchWidth = std::min(dispatchWidth, outputWidth - outputOffsetX);
	dispatchHeight = std::min(dispatchHeight, outputHeight - outputOffsetY);
	if (!dispatchWidth || !dispatchHeight)
		return false;

	FoveatedPeripheryCB cbData{};
	cbData.outputDim = { static_cast<float>(outputWidth), static_cast<float>(outputHeight) };
	cbData.invOutputDim = {
		outputWidth > 0 ? 1.0f / static_cast<float>(outputWidth) : 0.0f,
		outputHeight > 0 ? 1.0f / static_cast<float>(outputHeight) : 0.0f
	};
	cbData.invSourceDim = {
		sourceWidth > 0 ? 1.0f / static_cast<float>(sourceWidth) : 0.0f,
		sourceHeight > 0 ? 1.0f / static_cast<float>(sourceHeight) : 0.0f
	};
	const auto sourceRegion = FoveatedRegionPlan::ClampNormalizedTextureRegion(sourceScaleX, sourceScaleY, sourceOffsetX, sourceOffsetY);
	cbData.sourceScale = sourceRegion.scale;
	cbData.sourceOffset = sourceRegion.offset;
	cbData.dispatchDim = { static_cast<float>(dispatchWidth), static_cast<float>(dispatchHeight) };
	cbData.outputOffset = { static_cast<float>(outputOffsetX), static_cast<float>(outputOffsetY) };
	cbData.jitter = visualizeMask ? float2{} : GetJitterForDispatch();
	centerScale = ClampFoveatedCenterScale(centerScale);
	centerHorizontalScale = ClampFoveatedCenterHorizontalScale(centerHorizontalScale);
	const bool showThreeZoneMask = visualizeMask && settings.periphery_taa_enable;
	const float centerFeather = GetNormalFoveatedBlendFeather(settings, showThreeZoneMask);
	const float taaOuterScale = ClampPeripheryTAAOuterScaleForCenter(settings.periphery_taa_outer_scale, centerScale);
	cbData.centerAndMask = {
		centerOffsetX,
		centerOffsetY,
		visualizeMask ? 1.0f : 0.0f,
		showThreeZoneMask ? 1.0f : 0.0f
	};
	cbData.tuning0 = {
		centerScale,
		centerFeather,
		centerHorizontalScale,
		taaOuterScale
	};
	if (visualizeMask) {
		const auto offsets = GetResolvedFoveatedMaskCenterOffsets(settings.periphery_taa_enable);
		const uint32_t otherEye = 1u - eyeIndex;
		cbData.preview = { offsets[otherEye].x, offsets[otherEye].y, static_cast<float>(eyeIndex),
			FoveatedCommon::IsActiveCoverage(centerScale) ? 0.0f : 1.0f };
		cbData.previewClipToOtherEye = GetFoveatedEyeClipProjection(eyeIndex);
		cbData.previewArea.y = FoveatedMaskCalibration::Inverse(
								   FoveatedMaskCalibration::FromClipProjection(cbData.previewClipToOtherEye))
		                               .has_value() ?
		                           1.0f :
		                           0.0f;
#ifdef DEVBENCH_BRIDGE_ENABLED
		cbData.previewArea.z = foveatedMaskBinocularGapVisualization ? 1.0f : 0.0f;
#endif
		cbData.previewArea.x = FoveatedMaskVisualization::MeasureCoverage(centerScale, centerFeather,
			centerHorizontalScale, centerOffsetX, centerOffsetY, showThreeZoneMask, taaOuterScale)
		                           .savedPercent;
	}
	foveatedPeripheryCB->Update(cbData);

	if (keepBindingsBound) {
		auto state = globals::state;
		if (state && state->frameAnnotations)
			state->BeginPerfEvent("Foveated Periphery");
		context->Dispatch((dispatchWidth + 7u) >> 3, (dispatchHeight + 7u) >> 3, 1);
		if (state && state->frameAnnotations)
			state->EndPerfEvent();
	} else {
		ID3D11Buffer* cb = foveatedPeripheryCB->CB();
		ID3D11SamplerState* samplers[1] = { deferred->linearSampler };
		ID3D11ShaderResourceView* srvs[1] = { sourceSRV };
		ID3D11UnorderedAccessView* uavs[1] = { outputUAV };

		context->CSSetShader(peripheryCS, nullptr, 0);
		context->CSSetConstantBuffers(0, 1, &cb);
		context->CSSetSamplers(0, 1, samplers);
		context->CSSetShaderResources(0, 1, srvs);
		context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		auto state = globals::state;
		if (state && state->frameAnnotations)
			state->BeginPerfEvent("Foveated Periphery");
		context->Dispatch((dispatchWidth + 7u) >> 3, (dispatchHeight + 7u) >> 3, 1);
		if (state && state->frameAnnotations)
			state->EndPerfEvent();

		ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
		ID3D11UnorderedAccessView* nullUAV[1] = { nullptr };
		ID3D11SamplerState* nullSampler[1] = { nullptr };
		ID3D11Buffer* nullCB[1] = { nullptr };
		context->CSSetShaderResources(0, 1, nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);
		context->CSSetSamplers(0, 1, nullSampler);
		context->CSSetConstantBuffers(0, 1, nullCB);
		context->CSSetShader(nullptr, nullptr, 0);
	}
	return true;
}

bool Upscaling::UsesFullImageFoveatedBlend(bool forceFullImage) const noexcept
{
	return forceFullImage || (IsNeuralRenderingRequested() &&
								 !NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly,
									 globals::game::isVR, settings.neuralRenderingRenderscaleFov));
}

bool Upscaling::DispatchFoveatedBlendPass(ID3D11ShaderResourceView* centerSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t outputWidthPerEye, uint32_t outputHeight, const FoveatedDispatchRect& rect, const FoveatedRegionPlan::Rect& visibleOutput, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather, uint32_t targetOffsetX, ID3D11ShaderResourceView* baselineCenterSRV, ID3D11ShaderResourceView* characterMaskSRV, uint32_t finalLdrColorMode, bool forceFullImage, const NeuralRendering::ComputeSubrect* characterMaskSupport, bool providerBlending, const FoveatedRegionPlan::Rect* partialNeuralOutput)
{
	if (!centerSRV || !outputUAV || rect.outputWidth == 0 || rect.outputHeight == 0 || !foveatedCenterBlendCB)
		return false;
	const bool fullImage = UsesFullImageFoveatedBlend(forceFullImage);
	if (partialNeuralOutput) {
		if (!baselineCenterSRV || characterMaskSRV || characterMaskSupport || providerBlending || finalLdrColorMode ||
			!FoveatedBlendPolicy::CanFusePartialNeural(fullImage, centerFeather) ||
			!partialNeuralOutput->IsValid() || partialNeuralOutput->minX < visibleOutput.minX ||
			partialNeuralOutput->minY < visibleOutput.minY || partialNeuralOutput->maxX > visibleOutput.maxX ||
			partialNeuralOutput->maxY > visibleOutput.maxY)
			return false;
	} else if ((baselineCenterSRV == nullptr) != (characterMaskSRV == nullptr) ||
			   (characterMaskSRV == nullptr) != (characterMaskSupport == nullptr))
		return false;
	if (!visibleOutput.IsValid())
		return false;

	D3D11_UNORDERED_ACCESS_VIEW_DESC outputView{};
	outputUAV->GetDesc(&outputView);
	if (outputView.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D)
		return false;
	auto* blendCS = GetFoveatedCenterBlendCS(outputView.Format);
	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!blendCS || !context || !deferred || !deferred->linearSampler)
		return false;
	const uint32_t rectMinX = rect.outputOffsetX;
	const uint32_t rectMinY = rect.outputOffsetY;
	const uint32_t rectMaxX = rect.outputOffsetX + rect.outputWidth;
	const uint32_t rectMaxY = rect.outputOffsetY + rect.outputHeight;
	if (visibleOutput.minX < rectMinX || visibleOutput.minY < rectMinY ||
		visibleOutput.maxX > rectMaxX || visibleOutput.maxY > rectMaxY ||
		visibleOutput.maxX > outputWidthPerEye ||
		visibleOutput.maxY > outputHeight) {
		return false;
	}

	const uint32_t actualDispatchWidth = visibleOutput.Width();
	const uint32_t actualDispatchHeight = visibleOutput.Height();
	const uint32_t sourceOffsetX = visibleOutput.minX - rectMinX;
	const uint32_t sourceOffsetY = visibleOutput.minY - rectMinY;

	FoveatedCenterBlendCB cbData{};
	cbData.invOutputDim = {
		outputWidthPerEye > 0 ? 1.0f / static_cast<float>(outputWidthPerEye) : 0.0f,
		outputHeight > 0 ? 1.0f / static_cast<float>(outputHeight) : 0.0f
	};
	cbData.centerScale = ClampFoveatedCenterScale(centerScale);
	cbData.centerFeather = ClampFoveatedBlendFeather(centerFeather);
	cbData.centerOffset = centerOffset;
	cbData.outputOffset = { static_cast<float>(visibleOutput.minX), static_cast<float>(visibleOutput.minY) };
	cbData.dispatchDim = { static_cast<float>(actualDispatchWidth), static_cast<float>(actualDispatchHeight) };
	cbData.sourceOffset = { static_cast<float>(sourceOffsetX), static_cast<float>(sourceOffsetY) };
	cbData.invSourceDim = {
		rect.outputWidth > 0 ? 1.0f / static_cast<float>(rect.outputWidth) : 0.0f,
		rect.outputHeight > 0 ? 1.0f / static_cast<float>(rect.outputHeight) : 0.0f
	};
	cbData.centerHorizontalScale = ClampFoveatedCenterHorizontalScale(centerHorizontalScale);
	cbData.targetOffsetX = targetOffsetX;
	cbData.characterSelectionMode = partialNeuralOutput ? FoveatedBlendPolicy::PartialNeuralSelection :
	                                characterMaskSRV    ? (providerBlending ? 2u : 1u) :
	                                                      0u;
	cbData.finalLdrColorMode = finalLdrColorMode;
	cbData.fullImage = fullImage ? 1u : 0u;
	if (partialNeuralOutput) {
		cbData.characterMaskBounds = { static_cast<float>(partialNeuralOutput->minX), static_cast<float>(partialNeuralOutput->minY),
			static_cast<float>(partialNeuralOutput->maxX), static_cast<float>(partialNeuralOutput->maxY) };
	} else if (characterMaskSRV) {
		const auto& support = *characterMaskSupport;
		cbData.characterMaskBounds = {
			support.baseX * cbData.invSourceDim.x,
			support.baseY * cbData.invSourceDim.y,
			(support.baseX + support.width) * cbData.invSourceDim.x,
			(support.baseY + support.height) * cbData.invSourceDim.y
		};
	}
	cbData.blendFalloff = GetFoveatedBlendFalloff();
	foveatedCenterBlendCB->Update(cbData);

	ID3D11Buffer* cb = foveatedCenterBlendCB->CB();
	ID3D11SamplerState* samplers[1] = { deferred->linearSampler };
	ID3D11ShaderResourceView* srvs[3] = {
		centerSRV,
		baselineCenterSRV,
		characterMaskSRV,
	};
	ID3D11UnorderedAccessView* uavs[1] = { outputUAV };
	ID3D11ShaderResourceView* previousSecondarySRVs[2]{};
	context->CSGetShaderResources(1, ARRAYSIZE(previousSecondarySRVs), previousSecondarySRVs);
	auto clearBindings = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRVs[3]{};
		ID3D11UnorderedAccessView* nullUAV = nullptr;
		ID3D11SamplerState* nullSampler = nullptr;
		ID3D11Buffer* nullCB = nullptr;
		context->CSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CSSetSamplers(0, 1, &nullSampler);
		context->CSSetConstantBuffers(0, 1, &nullCB);
		context->CSSetShader(nullptr, nullptr, 0);
		context->CSSetShaderResources(
			1, ARRAYSIZE(previousSecondarySRVs), previousSecondarySRVs);
		for (auto* view : previousSecondarySRVs) {
			if (view)
				view->Release();
		}
	});

	context->CSSetShader(blendCS, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetSamplers(0, 1, samplers);
	// A previous output can otherwise suppress an overlapping input before it is rebound.
	ID3D11UnorderedAccessView* nullOutput = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &nullOutput, nullptr);
	context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
	ID3D11ShaderResourceView* boundSRVs[3]{};
	winrt::com_ptr<ID3D11UnorderedAccessView> boundUAV;
	context->CSGetShaderResources(0, ARRAYSIZE(boundSRVs), boundSRVs);
	context->CSGetUnorderedAccessViews(0, 1, boundUAV.put());
	const bool bindingsValid =
		boundSRVs[0] == centerSRV &&
		(!baselineCenterSRV || boundSRVs[1] == baselineCenterSRV) &&
		(!characterMaskSRV || boundSRVs[2] == characterMaskSRV) &&
		boundUAV.get() == outputUAV;
	for (auto* view : boundSRVs) {
		if (view)
			view->Release();
	}
	if (!bindingsValid)
		return false;
	auto state = globals::state;
	if (state && state->frameAnnotations)
		state->BeginPerfEvent(characterMaskSRV ?
								  "DLSS5 Character Composite" :
								  "Foveated Center Blend");
	const auto dispatch = [&]() {
		context->Dispatch(
			(actualDispatchWidth + 7u) >> 3,
			(actualDispatchHeight + 7u) >> 3,
			1);
	};
	if (characterMaskSRV) {
		CS_GPU_PASS("Upscaling::DLSS5CharacterComposite");
		dispatch();
	} else {
		dispatch();
	}
	if (state && state->frameAnnotations)
		state->EndPerfEvent();
	return !MarkSubmitStageDeviceLostIfDeviceRemoved("foveated center blend");
}

bool Upscaling::DispatchFoveatedSpatialComposite(ID3D11ShaderResourceView* peripherySRV, ID3D11ShaderResourceView* centerSRV, ID3D11UnorderedAccessView* outputUAV, uint32_t peripherySourceWidth, uint32_t peripherySourceHeight, uint32_t outputWidth, uint32_t outputHeight, const FoveatedDispatchRect& centerRect, float peripherySourceScaleX, float peripherySourceScaleY, float peripherySourceOffsetX, float peripherySourceOffsetY, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather, bool discardExterior, uint32_t exteriorSupportPadding)
{
	CS_GPU_PASS("Upscaling::FoveatedSpatialComposite");
	if (!peripherySRV || !centerSRV || !outputUAV || !peripherySourceWidth || !peripherySourceHeight ||
		!outputWidth || !outputHeight || !centerRect.outputWidth || !centerRect.outputHeight || !foveatedSpatialCompositeCB) {
		return false;
	}

	Microsoft::WRL::ComPtr<ID3D11Resource> peripheryResource, centerResource, outputResource;
	peripherySRV->GetResource(peripheryResource.GetAddressOf());
	centerSRV->GetResource(centerResource.GetAddressOf());
	outputUAV->GetResource(outputResource.GetAddressOf());
	const auto outputIdentity = Util::GetComIdentity(outputResource.Get());
	const auto peripheryIdentity = Util::GetComIdentity(peripheryResource.Get());
	const auto centerIdentity = Util::GetComIdentity(centerResource.Get());
	if (!outputIdentity || !peripheryIdentity || !centerIdentity ||
		outputIdentity == peripheryIdentity || outputIdentity == centerIdentity)
		return false;

	auto* compositeCS = GetFoveatedSpatialCompositeCS();
	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!compositeCS || !context || !deferred || !deferred->linearSampler)
		return false;

	FoveatedSpatialCompositeCB cbData{};
	cbData.outputDim = { static_cast<float>(outputWidth), static_cast<float>(outputHeight) };
	cbData.invOutputDim = { 1.0f / static_cast<float>(outputWidth), 1.0f / static_cast<float>(outputHeight) };
	cbData.invPeripherySourceDim = { 1.0f / static_cast<float>(peripherySourceWidth), 1.0f / static_cast<float>(peripherySourceHeight) };
	cbData.peripherySourceScale = { peripherySourceScaleX, peripherySourceScaleY };
	cbData.peripherySourceOffset = { peripherySourceOffsetX, peripherySourceOffsetY };
	cbData.jitter = GetJitterForDispatch();
	cbData.centerRectOffset = { static_cast<float>(centerRect.outputOffsetX), static_cast<float>(centerRect.outputOffsetY) };
	cbData.centerRectDim = { static_cast<float>(centerRect.outputWidth), static_cast<float>(centerRect.outputHeight) };
	cbData.invCenterSourceDim = { 1.0f / static_cast<float>(centerRect.outputWidth), 1.0f / static_cast<float>(centerRect.outputHeight) };
	cbData.centerOffset = centerOffset;
	cbData.tuning = {
		ClampFoveatedCenterScale(centerScale),
		ClampPeripheryTAACenterBlendFeather(
			std::isfinite(centerFeather) ? centerFeather : FoveatedCommon::kCenterFeather),
		ClampFoveatedCenterHorizontalScale(centerHorizontalScale),
		GetFoveatedBlendFalloff()
	};
	if (discardExterior && FoveatedExterior::Mask{ cbData.tuning.x, cbData.tuning.y, cbData.tuning.z, centerOffset }.IsValid()) {
		const float supportPadding = static_cast<float>(std::max(exteriorSupportPadding, FoveatedExterior::kOutputSupportPadding));
		cbData.exteriorPolicy = {
			supportPadding * cbData.invOutputDim.x,
			supportPadding * cbData.invOutputDim.y,
			1.0f,
			0.0f
		};
	}
	foveatedSpatialCompositeCB->Update(cbData);

	ID3D11Buffer* cb = foveatedSpatialCompositeCB->CB();
	ID3D11SamplerState* samplers[1] = { deferred->linearSampler };
	ID3D11ShaderResourceView* srvs[2] = { peripherySRV, centerSRV };
	ID3D11UnorderedAccessView* uavs[1] = { outputUAV };
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> previousCenterSRV;
	context->CSGetShaderResources(1, 1, previousCenterSRV.GetAddressOf());
	auto clearBindings = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRVs[2]{};
		ID3D11UnorderedAccessView* nullUAV = nullptr;
		ID3D11SamplerState* nullSampler = nullptr;
		ID3D11Buffer* nullCB = nullptr;
		context->CSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CSSetSamplers(0, 1, &nullSampler);
		context->CSSetConstantBuffers(0, 1, &nullCB);
		context->CSSetShader(nullptr, nullptr, 0);
		ID3D11ShaderResourceView* previous = previousCenterSRV.Get();
		context->CSSetShaderResources(1, 1, &previous);
	});
	context->CSSetShader(compositeCS, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetSamplers(0, 1, samplers);
	context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

	auto state = globals::state;
	if (state && state->frameAnnotations)
		state->BeginPerfEvent("Foveated Spatial Composite");
	context->Dispatch((outputWidth + 7u) >> 3, (outputHeight + 7u) >> 3, 1);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (IsVRRenderScaleGPUPerformanceTelemetryActive()) {
		RecordVRRenderScaleGPUPerformanceCounter(VRRenderScaleGPUPerformanceCounter::SpatialCompositeDispatches);
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::SpatialCompositePixels,
			static_cast<uint64_t>(outputWidth) * outputHeight);
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::SpatialCenterPixels,
			static_cast<uint64_t>(centerRect.outputWidth) * centerRect.outputHeight);
	}
#endif
	if (state && state->frameAnnotations)
		state->EndPerfEvent();

	return !MarkSubmitStageDeviceLostIfDeviceRemoved("foveated spatial composite");
}

FidelityFX::UpscaleResult Upscaling::DispatchVendorEyeRegion(UpscaleMethod a_upscaleMethod, const Upscaling::VendorEyeDispatchParams& params)
{
	if (a_upscaleMethod == UpscaleMethod::kDLSS)
		streamline.ClearLastDLSSFailureState();

	if (!IsVendorUpscalingMethod(a_upscaleMethod) || params.eyeIndex >= 2)
		return FidelityFX::UpscaleResult::Failed;
	if (!params.inputWidth || !params.inputHeight || !params.outputWidth || !params.outputHeight)
		return FidelityFX::UpscaleResult::Failed;
	if (!params.colorIn || !params.depth || !params.motionVectors || !params.reactiveMask || !params.transparencyMask || !params.colorOut)
		return FidelityFX::UpscaleResult::Failed;

	const auto validateTexture = [&](ID3D11Resource* resource, const char* resourceName, uint32_t requiredWidth, uint32_t requiredHeight) {
		D3D11_TEXTURE2D_DESC desc{};
		if (!TryGetTexture2DDesc(resource, desc)) {
			logger::debug(
				"[Upscaling] {} {} eye {} failed because {} is not a Texture2D.",
				params.label ? params.label : "vendor eye dispatch",
				magic_enum::enum_name(a_upscaleMethod),
				params.eyeIndex,
				resourceName);
			return false;
		}

		if (desc.Width < requiredWidth || desc.Height < requiredHeight) {
			logger::debug(
				"[Upscaling] {} {} eye {} failed because {} is too small. required={}x{} actual={}x{}",
				params.label ? params.label : "vendor eye dispatch",
				magic_enum::enum_name(a_upscaleMethod),
				params.eyeIndex,
				resourceName,
				requiredWidth,
				requiredHeight,
				desc.Width,
				desc.Height);
			return false;
		}

		return true;
	};

	const bool validateResourceDescs = globals::state && globals::state->IsDeveloperMode();
	if (validateResourceDescs) {
		if (!validateTexture(params.colorIn, "color input", params.inputWidth, params.inputHeight) ||
			!validateTexture(params.depth, "depth input", params.inputWidth, params.inputHeight) ||
			!validateTexture(params.motionVectors, "motion-vector input", params.inputWidth, params.inputHeight) ||
			!validateTexture(params.reactiveMask, "reactive mask input", params.inputWidth, params.inputHeight) ||
			!validateTexture(params.transparencyMask, "transparency mask input", params.inputWidth, params.inputHeight) ||
			!validateTexture(params.colorOut, "color output", params.outputWidth, params.outputHeight)) {
			return FidelityFX::UpscaleResult::Failed;
		}
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordSubmitFreshnessVendorAttempt(params.eyeIndex, a_upscaleMethod);
#endif
	if (a_upscaleMethod == UpscaleMethod::kDLSS) {
		const sl::Extent extentIn{ 0u, 0u, params.inputWidth, params.inputHeight };
		const sl::Extent extentOut{ 0u, 0u, params.outputWidth, params.outputHeight };
		const sl::ViewportHandle viewport = params.eyeIndex == 1 ? streamline.viewportRight : streamline.viewport;
		const bool evaluated = streamline.EvaluateDLSS(
			viewport,
			params.eyeIndex,
			params.colorIn,
			params.colorOut,
			params.depth,
			params.motionVectors,
			params.reactiveMask,
			params.transparencyMask,
			extentIn,
			extentOut,
			params.outputWidth,
			params.label,
			params.dlssViewportRole,
			params.useAuthoritativeDLSSProfile,
			params.authoritativeDLSSQualityMode,
			params.authoritativeDLSSPreset, params.dlssViewportCrop);
		if (params.dlssViewportRole == Streamline::DLSSViewportRole::FullEye)
			RecordVRRenderScaleFullEyeEvaluation(a_upscaleMethod, params.eyeIndex, evaluated);
		return evaluated ? FidelityFX::UpscaleResult::Ready : FidelityFX::UpscaleResult::Failed;
	}

	if (a_upscaleMethod == UpscaleMethod::kFSR) {
		const float motionVectorScaleX = std::isfinite(params.motionVectorScaleX) && params.motionVectorScaleX > 0.0f ?
		                                     params.motionVectorScaleX :
		                                     static_cast<float>(params.inputWidth);
		const float motionVectorScaleY = std::isfinite(params.motionVectorScaleY) && params.motionVectorScaleY > 0.0f ?
		                                     params.motionVectorScaleY :
		                                     static_cast<float>(params.inputHeight);
		const auto dispatchResult = fidelityFX.UpscaleRegion(
			params.eyeIndex,
			params.colorIn,
			params.depth,
			params.motionVectors,
			params.reactiveMask,
			params.transparencyMask,
			params.colorOut,
			params.inputWidth,
			params.inputHeight,
			params.outputWidth,
			params.outputHeight,
			motionVectorScaleX,
			motionVectorScaleY,
			settings.sharpnessFSR);
		if (dispatchResult == FidelityFX::UpscaleResult::Failed) {
			HandleFSRLifecycleDeviceLoss(
				fidelityFX.ProbeFSRDeviceStatus(),
				"FSR region dispatch");
		}
		if (params.dlssViewportRole == Streamline::DLSSViewportRole::FullEye &&
			dispatchResult != FidelityFX::UpscaleResult::Deferred) {
			RecordVRRenderScaleFullEyeEvaluation(
				a_upscaleMethod, params.eyeIndex, dispatchResult == FidelityFX::UpscaleResult::Ready);
		}
		return dispatchResult;
	}

	return FidelityFX::UpscaleResult::Failed;
}

void Upscaling::InvalidatePreparedEyeInputs()
{
	++perEyeInputContentSerial;
	perEyeInputPreparedFrame = std::numeric_limits<uint32_t>::max();
}

Texture2D* Upscaling::GetFoveatedCenterInput(uint32_t eye, UpscalingTextures::CenterInput role) const
{
	if (eye >= 2)
		return nullptr;
	const std::array staged{ foveatedCenterColorIn[eye].get(), foveatedCenterDepth[eye].get(),
		foveatedCenterMotionVectors[eye].get(), foveatedCenterReactiveMask[eye].get(), foveatedCenterTransparencyMask[eye].get() };
	const std::array prepared{ vrIntermediateColorIn[eye].get(), vrIntermediateDepth[eye].get(),
		vrIntermediateMotionVectors[eye].get(), vrIntermediateReactiveMask[eye].get(), vrIntermediateTransparencyMask[eye].get() };
	const auto index = static_cast<size_t>(role);
	if (index >= staged.size())
		return nullptr;
	const auto& bundle = foveatedBorrowedInputs[eye];
	if (!bundle.device)
		return staged[index];
	// Retention checks need allocation identity even after its contents expire.
	auto* input = prepared[index];
	return input && bundle.sources[index].Matches(input->resource.get()) &&
	               bundle.views[index].get() == input->srv.get() ?
	           input :
	           nullptr;
}

bool Upscaling::RetireStagedFoveatedInputs(uint32_t eye)
{
	if (eye >= 2)
		return false;
	if (!foveatedCenterColorIn[eye] && !foveatedCenterDepth[eye] && !foveatedCenterMotionVectors[eye] &&
		!foveatedCenterReactiveMask[eye] && !foveatedCenterTransparencyMask[eye])
		return true;
	RetiredVRIntermediateTextures retired{};
	if (!PrepareVRIntermediateRetirement(retired))
		return false;
	retired.colorIn[eye] = std::move(foveatedCenterColorIn[eye]);
	retired.depth[eye] = std::move(foveatedCenterDepth[eye]);
	retired.motionVectors[eye] = std::move(foveatedCenterMotionVectors[eye]);
	retired.reactiveMask[eye] = std::move(foveatedCenterReactiveMask[eye]);
	retired.transparencyMask[eye] = std::move(foveatedCenterTransparencyMask[eye]);
	EnqueueVRIntermediateRetirement(std::move(retired));
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	return true;
}

bool Upscaling::TryBorrowFoveatedCenterInputs(uint32_t eye, uint32_t width, uint32_t height,
	uint32_t sourceFrame, uint64_t neuralGeneration, bool validateOnly)
{
	const auto* state = globals::state;
	if (!state || perEyeInputPreparedFrame != state->frameCount || sourceFrame != state->frameCount ||
		HasQuarantinedVRGuideInputs())
		return false;
	const std::array prepared{ vrIntermediateColorIn[eye].get(), vrIntermediateDepth[eye].get(),
		vrIntermediateMotionVectors[eye].get(), vrIntermediateReactiveMask[eye].get(), vrIntermediateTransparencyMask[eye].get() };
	UpscalingTextures::FoveatedInputBundle::Sources sources{};
	UpscalingTextures::FoveatedInputBundle::Views views{};
	for (size_t index = 0; index < prepared.size(); ++index) {
		if (!prepared[index])
			return false;
		sources[index] = prepared[index]->resource.get();
		views[index] = prepared[index]->srv.get();
	}
	const uint32_t generation = GetVRVendorEvaluationContractGeneration(UpscaleMethod::kDLSS);
	if (vrIntermediateTextureGeneration != generation)
		return false;
	const UpscalingTextures::FoveatedInputBundle::Stamp stamp{
		.content = perEyeInputContentSerial,
		.neuralGeneration = neuralGeneration,
		.depthGeneration = globals::features::reverseZ.GetGeneration(),
		.frame = state->frameCount,
		.sourceFrame = sourceFrame,
		.vendorGeneration = generation,
		.eye = eye,
		.reversedDepth = globals::features::reverseZ.GetConvention() == Depth::Convention::Reversed
	};
	auto& bundle = foveatedBorrowedInputs[eye];
	if (validateOnly)
		return bundle.Matches(globals::d3d::device, globals::d3d::context, sources, views, stamp);
	UpscalingTextures::FoveatedInputBundle candidate;
	if (!candidate.Capture(globals::d3d::device, globals::d3d::context, sources, views, width, height, stamp) ||
		!RetireStagedFoveatedInputs(eye))
		return false;
	bundle = std::move(candidate);
	return true;
}

FidelityFX::UpscaleResult Upscaling::DispatchSingleFoveatedVendorEye(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, ID3D11Resource* colorIn, ID3D11Resource* depthIn, ID3D11Resource* motionVectorsIn, ID3D11Resource* reactiveMaskIn, ID3D11Resource* transparencyMaskIn, uint32_t outputWidthPerEye, uint32_t outputHeight, uint32_t inputWidthPerEye, uint32_t inputHeight, float centerScale, float centerHorizontalScale, const float2& centerOffset, float centerFeather, uint32_t colorInputBaseOffsetX, uint32_t depthInputBaseOffsetX, uint32_t auxInputBaseOffsetX, ID3D11UnorderedAccessView* outputUAV, Streamline::DLSSViewportRole dlssViewportRole, UINT submitSourceSubresource, const D3D11_BOX* submitSourceBox, bool compositeCenter, NeuralCenterPhase neuralCenterPhase, bool neuralEyeApplied, NeuralCenterDispatchResult* neuralResult, bool neuralDirectCommit, bool neuralDirectOutputMayNeedRestore, NeuralRendering::RendererApplyArgs* neuralBatchArgs, uint32_t neuralSourceFrame, uint64_t neuralGeneration)
{
	if (neuralResult)
		*neuralResult = {};
	if (neuralBatchArgs && neuralCenterPhase == NeuralCenterPhase::Stage)
		*neuralBatchArgs = {};
	if (!SupportsFoveatedVendorDispatch(a_upscaleMethod))
		return FidelityFX::UpscaleResult::Failed;

	const bool useFSR = a_upscaleMethod == UpscaleMethod::kFSR;
	const bool neuralRenderingRequested =
		neuralCenterPhase != NeuralCenterPhase::Disabled &&
		a_upscaleMethod == UpscaleMethod::kDLSS &&
		IsNeuralRenderingRequested() &&
		GetLatchedNeuralRenderingInsertionPoint() ==
			NeuralRendering::InsertionPoint::UpscaledCenter &&
		!IsNeuralRenderingInsertionTransitionBlocked() &&
		!IsNeuralRenderingFrameGenerationBlocked();
	if (neuralResult)
		neuralResult->requested = neuralRenderingRequested;

	if (eyeIndex > 1)
		return FidelityFX::UpscaleResult::Failed;

	const auto& rect = foveatedRectCache.Rect(eyeIndex);
	if (!rect.outputWidth || !rect.outputHeight || !rect.inputWidth || !rect.inputHeight)
		return FidelityFX::UpscaleResult::Failed;

	const bool createFsrViews = useFSR;
	const uint32_t centerInputAllocationWidth = useFSR ? std::max(rect.inputWidth, outputWidthPerEye) : rect.inputWidth;
	const uint32_t centerInputAllocationHeight = useFSR ? std::max(rect.inputHeight, outputHeight) : rect.inputHeight;
	const uint32_t neuralOutputWidth = NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) ? rect.inputWidth : rect.outputWidth;
	const uint32_t neuralOutputHeight = NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) ? rect.inputHeight : rect.outputHeight;
	const bool characterVisualIsolation =
		neuralRenderingRequested &&
		UsesCharacterVisualIsolation(settings) &&
		NeuralRendering::RunsAfterDlss(GetNeuralRenderingArrangement());
	const bool submitStageDLSSCenter =
		a_upscaleMethod == UpscaleMethod::kDLSS &&
		dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter;
	const bool useSubmitNeuralFloatBridge =
		NeuralRendering::UsesSubmitNeuralFloatBridge(
			submitStageDLSSCenter, neuralRenderingRequested, GetNeuralRenderingArrangement());
	const bool directNeuralCommit =
		neuralRenderingRequested &&
		neuralDirectCommit &&
		!NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement());
	const bool validateStagedResources =
		neuralCenterPhase == NeuralCenterPhase::Resolve;
	// Face redistribution reads these immutable sources into separate model targets.
	const bool borrowEligible = neuralRenderingRequested &&
#ifdef DEVBENCH_BRIDGE_ENABLED
	                            settings.neuralReconstructionTuning == NeuralRendering::ReconstructionTuning{} &&
#endif
	                            NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) &&
	                            !UsesCharacterVisualIsolation(settings) && !settings.neuralCharacterPackedCrops &&
	                            settings.neuralRenderingSingleSubrectScale == 1.0f &&
	                            dlssViewportRole == Streamline::DLSSViewportRole::FoveatedCenter &&
	                            !GetSubmitTemporalSnapshotForDispatch() && !submitSourceBox && submitSourceSubresource == 0 &&
	                            colorInputBaseOffsetX == 0 && depthInputBaseOffsetX == 0 && auxInputBaseOffsetX == 0 &&
	                            rect.inputOffsetX == 0 && rect.inputOffsetY == 0 &&
	                            rect.inputWidth == inputWidthPerEye && rect.inputHeight == inputHeight &&
	                            rect.outputOffsetX == 0 && rect.outputOffsetY == 0 &&
	                            rect.outputWidth == outputWidthPerEye && rect.outputHeight == outputHeight &&
	                            vrIntermediateColorIn[eyeIndex] && colorIn == vrIntermediateColorIn[eyeIndex]->resource.get() &&
	                            vrIntermediateDepth[eyeIndex] && depthIn == vrIntermediateDepth[eyeIndex]->resource.get() &&
	                            vrIntermediateMotionVectors[eyeIndex] && motionVectorsIn == vrIntermediateMotionVectors[eyeIndex]->resource.get() &&
	                            vrIntermediateReactiveMask[eyeIndex] && reactiveMaskIn == vrIntermediateReactiveMask[eyeIndex]->resource.get() &&
	                            vrIntermediateTransparencyMask[eyeIndex] && transparencyMaskIn == vrIntermediateTransparencyMask[eyeIndex]->resource.get();
	const bool wasBorrowed = static_cast<bool>(foveatedBorrowedInputs[eyeIndex].device);
	if (!validateStagedResources)
		foveatedBorrowedInputs[eyeIndex] = {};
	const bool borrowedInputs = borrowEligible && (!validateStagedResources || wasBorrowed) &&
	                            TryBorrowFoveatedCenterInputs(eyeIndex, rect.inputWidth, rect.inputHeight,
									neuralSourceFrame, neuralGeneration, validateStagedResources);
	// Resolve must not fall back to stale staged contents after a producer changes.
	if (validateStagedResources && wasBorrowed && !borrowedInputs)
		return FidelityFX::UpscaleResult::Failed;
	UpscalingTextures::TextureSourceDescription colorDescription;
	if ((!validateStagedResources && !UpscalingTextures::ValidExtent(rect.outputWidth, rect.outputHeight)) ||
		!colorDescription.Capture(colorIn))
		return FidelityFX::UpscaleResult::Failed;
	static constexpr std::array colorOutNames{ "Upscale_FoveatedCenter_ColorOut_Left", "Upscale_FoveatedCenter_ColorOut_Right" };
	static constexpr std::array colorInNames{ "Upscale_FoveatedCenter_ColorIn_Left", "Upscale_FoveatedCenter_ColorIn_Right" };
	static constexpr std::array depthNames{ "Upscale_FoveatedCenter_Depth_Left", "Upscale_FoveatedCenter_Depth_Right" };
	static constexpr std::array motionNames{ "Upscale_FoveatedCenter_MVec_Left", "Upscale_FoveatedCenter_MVec_Right" };
	static constexpr std::array reactiveNames{ "Upscale_FoveatedCenter_Reactive_Left", "Upscale_FoveatedCenter_Reactive_Right" };
	static constexpr std::array transparencyNames{ "Upscale_FoveatedCenter_Transparency_Left", "Upscale_FoveatedCenter_Transparency_Right" };
	static constexpr std::array neuralOutNames{ "NeuralRendering::FoveatedCenterOutputLeft", "NeuralRendering::FoveatedCenterOutputRight" };
	const auto prepareFoveatedTexture = [&]<class TexturePointer>(
											TexturePointer& a_texture,
											ID3D11Resource* a_source,
											uint32_t a_width,
											uint32_t a_height,
											bool a_copyBindFlags,
											bool a_requireSRV,
											bool a_requireUAV,
											bool a_requireRTV,
											const char* a_name) {
		const auto* sourceDescription = colorDescription.Matches(a_source) ? &colorDescription : nullptr;
		if (!validateStagedResources) {
			return EnsureFoveatedTexture(
				a_texture,
				a_source,
				a_width,
				a_height,
				a_copyBindFlags,
				a_requireSRV,
				a_requireUAV,
				a_requireRTV,
				a_name, DXGI_FORMAT_UNKNOWN, sourceDescription);
		}

		D3D11_TEXTURE2D_DESC sourceDesc{};
		if (sourceDescription)
			sourceDesc = sourceDescription->Desc();
		else if (!TryGetTexture2DDesc(a_source, sourceDesc))
			return false;
		return a_source &&
		       a_texture && a_texture->resource &&
		       a_texture->desc.Width == a_width &&
		       a_texture->desc.Height == a_height &&
		       a_texture->desc.Format == sourceDesc.Format &&
		       (!a_requireSRV || a_texture->srv) &&
		       (!a_requireUAV || a_texture->uav) &&
		       (!a_requireRTV || a_texture->rtv);
	};

	if (!prepareFoveatedTexture(foveatedCenterColorOut[eyeIndex], colorIn, rect.outputWidth, rect.outputHeight, false, true, createFsrViews, false, colorOutNames[eyeIndex]))
		return FidelityFX::UpscaleResult::Failed;
	if (!borrowedInputs) {
		if (!prepareFoveatedTexture(foveatedCenterColorIn[eyeIndex], colorIn, centerInputAllocationWidth, centerInputAllocationHeight, false, createFsrViews || NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()), false, false, colorInNames[eyeIndex]))
			return FidelityFX::UpscaleResult::Failed;
		// FSR already supplies numeric R32 depth. Raw DLSS depth uses the same
		// numeric storage but must be extracted from DSV sources through an SRV.
		if (!validateStagedResources) {
			if (!EnsureFoveatedTexture(foveatedCenterDepth[eyeIndex], depthIn,
					centerInputAllocationWidth, centerInputAllocationHeight,
					false, true, true, false, depthNames[eyeIndex],
					DXGI_FORMAT_R32_FLOAT))
				return FidelityFX::UpscaleResult::Failed;
		} else if (!foveatedCenterDepth[eyeIndex] || !foveatedCenterDepth[eyeIndex]->resource ||
				   !foveatedCenterDepth[eyeIndex]->srv || !foveatedCenterDepth[eyeIndex]->uav ||
				   foveatedCenterDepth[eyeIndex]->desc.Format != DXGI_FORMAT_R32_FLOAT ||
				   foveatedCenterDepth[eyeIndex]->desc.Width != centerInputAllocationWidth ||
				   foveatedCenterDepth[eyeIndex]->desc.Height != centerInputAllocationHeight) {
			return FidelityFX::UpscaleResult::Failed;
		}
		if (!prepareFoveatedTexture(foveatedCenterMotionVectors[eyeIndex], motionVectorsIn, centerInputAllocationWidth, centerInputAllocationHeight, false, createFsrViews, false, false, motionNames[eyeIndex]))
			return FidelityFX::UpscaleResult::Failed;
		if (!prepareFoveatedTexture(foveatedCenterReactiveMask[eyeIndex], reactiveMaskIn, centerInputAllocationWidth, centerInputAllocationHeight, false, createFsrViews, false, false, reactiveNames[eyeIndex]))
			return FidelityFX::UpscaleResult::Failed;
		if (!prepareFoveatedTexture(foveatedCenterTransparencyMask[eyeIndex], transparencyMaskIn, centerInputAllocationWidth, centerInputAllocationHeight, false, createFsrViews, false, false, transparencyNames[eyeIndex]))
			return FidelityFX::UpscaleResult::Failed;
	}

	auto* centerColor = GetFoveatedCenterInput(eyeIndex, UpscalingTextures::CenterInput::Color);
	auto* centerDepth = GetFoveatedCenterInput(eyeIndex, UpscalingTextures::CenterInput::Depth);
	auto* centerMotion = GetFoveatedCenterInput(eyeIndex, UpscalingTextures::CenterInput::Motion);
	auto* centerReactive = GetFoveatedCenterInput(eyeIndex, UpscalingTextures::CenterInput::Reactive);
	auto* centerTransparency = GetFoveatedCenterInput(eyeIndex, UpscalingTextures::CenterInput::Transparency);
	if (!centerColor || !centerDepth || !centerMotion || !centerReactive || !centerTransparency)
		return FidelityFX::UpscaleResult::Failed;

	bool neuralResourcesReady = neuralRenderingRequested;
	if (neuralResourcesReady && !useSubmitNeuralFloatBridge &&
		(!directNeuralCommit || characterVisualIsolation)) {
		const bool beforeDlss = NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement());
		neuralResourcesReady = beforeDlss ?
		                           EnsureReducedResolutionNeuralSelected(eyeIndex, colorIn, neuralOutputWidth, neuralOutputHeight, validateStagedResources, &colorDescription) :
		                           prepareFoveatedTexture(foveatedCenterNeuralOut[eyeIndex], colorIn, neuralOutputWidth, neuralOutputHeight,
									   false, true, false, false, neuralOutNames[eyeIndex]);
	}
	if (neuralResourcesReady && useSubmitNeuralFloatBridge) {
		neuralResourcesReady = PrepareSubmitNeuralFloatResources(
			eyeIndex, colorIn, neuralOutputWidth, neuralOutputHeight,
			directNeuralCommit, validateStagedResources, &colorDescription);
	}
	if (neuralResourcesReady) {
		neuralResourcesReady = (validateStagedResources || borrowedInputs) ?
		                           centerDepth &&
		                               centerDepth->srv != nullptr :
		                           EnsureFoveatedDepthGuideSRV(
									   *centerDepth,
									   depthNames[eyeIndex]);
	}

	auto context = globals::d3d::context;
	if (!context)
		return FidelityFX::UpscaleResult::Failed;

	const auto& plan = foveatedRectCache.Plan();
	if (!plan.IsValid())
		return FidelityFX::UpscaleResult::Failed;
	const auto& eyePlan = plan.eyes[eyeIndex];
	if (!eyePlan.IsValid())
		return FidelityFX::UpscaleResult::Failed;
	const float2 pinholeOffset = eyePlan.pinholeOffset;

	VendorEyeDispatchParams vendorParams{};
	vendorParams.eyeIndex = eyeIndex;
	vendorParams.inputWidth = rect.inputWidth;
	vendorParams.inputHeight = rect.inputHeight;
	vendorParams.outputWidth = rect.outputWidth;
	vendorParams.outputHeight = rect.outputHeight;
	vendorParams.motionVectorScaleX = static_cast<float>(std::max(inputWidthPerEye, 1u));
	vendorParams.motionVectorScaleY = static_cast<float>(std::max(inputHeight, 1u));
	vendorParams.dlssViewportCrop = {
		.fullInput = { inputWidthPerEye, inputHeight },
		.input = {
			rect.inputOffsetX,
			rect.inputOffsetY,
			rect.inputOffsetX + rect.inputWidth,
			rect.inputOffsetY + rect.inputHeight,
		},
		.fullOutput = { outputWidthPerEye, outputHeight },
		.output = {
			rect.outputOffsetX,
			rect.outputOffsetY,
			rect.outputOffsetX + rect.outputWidth,
			rect.outputOffsetY + rect.outputHeight,
		},
	};
	vendorParams.colorIn = centerColor->resource.get();
	vendorParams.depth = centerDepth->resource.get();
	vendorParams.motionVectors = centerMotion->resource.get();
	vendorParams.reactiveMask = centerReactive->resource.get();
	vendorParams.transparencyMask = centerTransparency->resource.get();
	vendorParams.colorOut = foveatedCenterColorOut[eyeIndex]->resource.get();
	vendorParams.dlssViewportRole = dlssViewportRole;
	vendorParams.label = dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
	                         "submit-stage foveated center" :
	                         "foveated center";
	auto* state = globals::state;
	const uint32_t currentFrame = state ? state->frameCount : std::numeric_limits<uint32_t>::max();
	const auto* temporalSnapshot = GetSubmitTemporalSnapshotForDispatch();
	const uint64_t currentCompositorCycle = temporalSnapshot ? temporalSnapshot->key.compositorCycle : 0;
	const uint32_t activeContractGeneration =
		submitStageDLSSCenter ?
			GetVRVendorEvaluationContractGeneration(a_upscaleMethod) :
			0u;
	const uint32_t runtimeQualityMode = submitStageDLSSCenter ? GetRuntimeQualityMode() : 0u;
	const uint32_t runtimeDLSSPreset = submitStageDLSSCenter ? GetRuntimeDLSSPreset() : kDLSSPresetK;
	const bool trackSubmitStageDLSSCenter = submitStageDLSSCenter && state && activeContractGeneration != 0 && submitSourceBox != nullptr;
	SubmitStageFoveatedCenterState centerKey{};
	if (trackSubmitStageDLSSCenter) {
		centerKey.ready = true;
		centerKey.frame = currentFrame;
		centerKey.compositorCycle = currentCompositorCycle;
		centerKey.sourceWorldFrame = neuralSourceFrame;
		centerKey.method = static_cast<uint32_t>(a_upscaleMethod);
		centerKey.generation = activeContractGeneration;
		centerKey.qualityMode = runtimeQualityMode;
		centerKey.dlssPreset = runtimeDLSSPreset;
		centerKey.inputWidth = rect.inputWidth;
		centerKey.inputHeight = rect.inputHeight;
		centerKey.outputWidth = rect.outputWidth;
		centerKey.outputHeight = rect.outputHeight;
		centerKey.motionVectorWidth = inputWidthPerEye;
		centerKey.motionVectorHeight = inputHeight;
		centerKey.colorInputBaseOffsetX = colorInputBaseOffsetX;
		centerKey.depthInputBaseOffsetX = depthInputBaseOffsetX;
		centerKey.auxInputBaseOffsetX = auxInputBaseOffsetX;
		centerKey.rectInputOffsetX = rect.inputOffsetX;
		centerKey.rectInputOffsetY = rect.inputOffsetY;
		centerKey.rectOutputOffsetX = rect.outputOffsetX;
		centerKey.rectOutputOffsetY = rect.outputOffsetY;
		centerKey.submitSourceSubresource = submitSourceSubresource;
		centerKey.submitSourceBoxLeft = submitSourceBox->left;
		centerKey.submitSourceBoxTop = submitSourceBox->top;
		centerKey.submitSourceBoxRight = submitSourceBox->right;
		centerKey.submitSourceBoxBottom = submitSourceBox->bottom;
		centerKey.dlssViewportCrop = vendorParams.dlssViewportCrop;
		centerKey.colorIn = colorIn;
		centerKey.depthIn = depthIn;
		centerKey.motionVectorsIn = motionVectorsIn;
		centerKey.reactiveMaskIn = reactiveMaskIn;
		centerKey.transparencyMaskIn = transparencyMaskIn;
		centerKey.colorOut = vendorParams.colorOut;
		centerKey.neuralOut = neuralRenderingRequested ?
		                          (useSubmitNeuralFloatBridge ?
										  GetSubmitNeuralFloatEvaluationOutput(
											  eyeIndex, directNeuralCommit) :
										  (directNeuralCommit ?
												  foveatedCenterColorOut[eyeIndex]->resource.get() :
												  (NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) ?
														  (foveatedCenterNeuralSelected[eyeIndex] ? foveatedCenterNeuralSelected[eyeIndex]->resource.get() : nullptr) :
														  (foveatedCenterNeuralOut[eyeIndex] ? foveatedCenterNeuralOut[eyeIndex]->resource.get() : nullptr)))) :
		                          nullptr;
		centerKey.neuralFloatIn = useSubmitNeuralFloatBridge &&
		                                  submitNeuralFloatColorIn[eyeIndex] ?
		                              submitNeuralFloatColorIn[eyeIndex]->resource.get() :
		                              nullptr;
		centerKey.neuralFloatOut = useSubmitNeuralFloatBridge &&
		                                   submitNeuralFloatColorOut[eyeIndex] ?
		                               submitNeuralFloatColorOut[eyeIndex]->resource.get() :
		                               nullptr;
		centerKey.neuralSettingsKey = neuralRenderingRequested ?
		                                  BuildNeuralRenderingSettingsKey(settings) :
		                                  0;
		centerKey.neuralRequested = neuralRenderingRequested;
	}
	auto matchesSubmitStageDLSSCenter = [](const SubmitStageFoveatedCenterState& a_cached, const SubmitStageFoveatedCenterState& a_key) {
		return a_cached.ready &&
		       VRSubmitTemporalSnapshot::MatchesProducer(a_cached.frame, a_cached.compositorCycle, a_key.frame, a_key.compositorCycle) &&
		       a_cached.sourceWorldFrame == a_key.sourceWorldFrame &&
		       a_cached.method == a_key.method &&
		       a_cached.generation == a_key.generation &&
		       a_cached.qualityMode == a_key.qualityMode &&
		       a_cached.dlssPreset == a_key.dlssPreset &&
		       a_cached.inputWidth == a_key.inputWidth &&
		       a_cached.inputHeight == a_key.inputHeight &&
		       a_cached.outputWidth == a_key.outputWidth &&
		       a_cached.outputHeight == a_key.outputHeight &&
		       a_cached.motionVectorWidth == a_key.motionVectorWidth &&
		       a_cached.motionVectorHeight == a_key.motionVectorHeight &&
		       a_cached.colorInputBaseOffsetX == a_key.colorInputBaseOffsetX &&
		       a_cached.depthInputBaseOffsetX == a_key.depthInputBaseOffsetX &&
		       a_cached.auxInputBaseOffsetX == a_key.auxInputBaseOffsetX &&
		       a_cached.rectInputOffsetX == a_key.rectInputOffsetX &&
		       a_cached.rectInputOffsetY == a_key.rectInputOffsetY &&
		       a_cached.rectOutputOffsetX == a_key.rectOutputOffsetX &&
		       a_cached.rectOutputOffsetY == a_key.rectOutputOffsetY &&
		       a_cached.submitSourceSubresource == a_key.submitSourceSubresource &&
		       a_cached.submitSourceBoxLeft == a_key.submitSourceBoxLeft &&
		       a_cached.submitSourceBoxTop == a_key.submitSourceBoxTop &&
		       a_cached.submitSourceBoxRight == a_key.submitSourceBoxRight &&
		       a_cached.submitSourceBoxBottom == a_key.submitSourceBoxBottom &&
		       a_cached.dlssViewportCrop == a_key.dlssViewportCrop &&
		       a_cached.colorIn == a_key.colorIn &&
		       a_cached.depthIn == a_key.depthIn &&
		       a_cached.motionVectorsIn == a_key.motionVectorsIn &&
		       a_cached.reactiveMaskIn == a_key.reactiveMaskIn &&
		       a_cached.transparencyMaskIn == a_key.transparencyMaskIn &&
		       a_cached.colorOut == a_key.colorOut &&
		       a_cached.neuralOut == a_key.neuralOut &&
		       a_cached.neuralFloatIn == a_key.neuralFloatIn &&
		       a_cached.neuralFloatOut == a_key.neuralFloatOut &&
		       a_cached.neuralSettingsKey == a_key.neuralSettingsKey &&
		       a_cached.neuralRequested == a_key.neuralRequested;
	};
	auto& centerState = submitStageFoveatedCenterState[eyeIndex];
	const bool reuseSubmitStageDLSSCenter =
		trackSubmitStageDLSSCenter &&
		centerState.ready &&
		matchesSubmitStageDLSSCenter(centerState, centerKey);
	const bool hasStagedSubmitTelemetry =
		trackSubmitStageDLSSCenter &&
		centerState.stageTelemetryReady &&
		matchesSubmitStageDLSSCenter(centerState, centerKey);
	if (reuseSubmitStageDLSSCenter && neuralResult) {
		neuralResult->requested = centerState.neuralRequested;
		neuralResult->attempted = centerState.neuralAttempted;
		neuralResult->applied = centerState.neuralApplied;
		neuralResult->dlssEvaluated = centerState.dlssEvaluated;
	}
	if (!reuseSubmitStageDLSSCenter) {
		if (neuralCenterPhase != NeuralCenterPhase::Resolve && !borrowedInputs) {
			D3D11_BOX colorSrcBox{
				colorInputBaseOffsetX + rect.inputOffsetX,
				rect.inputOffsetY,
				0u,
				colorInputBaseOffsetX + rect.inputOffsetX + rect.inputWidth,
				rect.inputOffsetY + rect.inputHeight,
				1u
			};
			D3D11_BOX depthSrcBox{
				depthInputBaseOffsetX + rect.inputOffsetX,
				rect.inputOffsetY,
				0u,
				depthInputBaseOffsetX + rect.inputOffsetX + rect.inputWidth,
				rect.inputOffsetY + rect.inputHeight,
				1u
			};
			D3D11_BOX auxSrcBox{
				auxInputBaseOffsetX + rect.inputOffsetX,
				rect.inputOffsetY,
				0u,
				auxInputBaseOffsetX + rect.inputOffsetX + rect.inputWidth,
				rect.inputOffsetY + rect.inputHeight,
				1u
			};

			context->CopySubresourceRegion(centerColor->resource.get(), 0, 0, 0, 0, colorIn, 0, &colorSrcBox);
			if (!CopyRawDepthRegion(depthIn, *centerDepth, depthSrcBox))
				return FidelityFX::UpscaleResult::Failed;
			context->CopySubresourceRegion(centerMotion->resource.get(), 0, 0, 0, 0, motionVectorsIn, 0, &auxSrcBox);
			context->CopySubresourceRegion(centerReactive->resource.get(), 0, 0, 0, 0, reactiveMaskIn, 0, &auxSrcBox);
			context->CopySubresourceRegion(centerTransparency->resource.get(), 0, 0, 0, 0, transparencyMaskIn, 0, &auxSrcBox);
		}

		bool neuralAttempted = false;
		bool neuralPrepared = false;
		bool neuralApplied = false;
		bool dlssEvaluated = false;
		auto applyNeuralRendering = [&](
										ID3D11Resource* a_colorInput,
										uint32_t a_colorWidth,
										uint32_t a_colorHeight,
										uint32_t a_neuralOutputWidth,
										uint32_t a_neuralOutputHeight) {
			ID3D11Resource* neuralOutput = nullptr;
			if (useSubmitNeuralFloatBridge) {
				neuralOutput = GetSubmitNeuralFloatEvaluationOutput(
					eyeIndex, directNeuralCommit);
			} else if (directNeuralCommit) {
				neuralOutput = foveatedCenterColorOut[eyeIndex]->resource.get();
			} else if (NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement())) {
				neuralOutput = foveatedCenterNeuralSelected[eyeIndex] ? foveatedCenterNeuralSelected[eyeIndex]->resource.get() : nullptr;
			} else if (foveatedCenterNeuralOut[eyeIndex]) {
				neuralOutput = foveatedCenterNeuralOut[eyeIndex]->resource.get();
			}
			if (!neuralResourcesReady || !neuralOutput ||
				!centerDepth ||
				!centerDepth->resource ||
				!centerDepth->srv ||
				!centerMotion ||
				!centerMotion->resource) {
				return false;
			}
			NeuralRendering::RendererApplyArgs args{};
			args.device = globals::d3d::device;
			args.context = context;
			args.featureSlot = eyeIndex +
			                   (dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ? 2u : 0u);
			args.frameId = globals::state ?
			                   globals::state->frameCount :
			                   std::numeric_limits<uint32_t>::max();
			args.sourceWorldFrame = neuralSourceFrame;
			args.generation = neuralGeneration;
			args.insertionPoint = NeuralRendering::InsertionPoint::UpscaledCenter;
			args.colorInput = a_colorInput;
			args.depthGuide = centerDepth->resource.get();
			args.depthGuideSRV = centerDepth->srv.get();
			const auto* depthSnapshot = GetSubmitTemporalSnapshotForDispatch();
			args.depthConvention = depthSnapshot ? depthSnapshot->key.depthConvention : globals::features::reverseZ.GetConvention();
			args.depthGeneration = depthSnapshot ? depthSnapshot->key.depthGeneration : globals::features::reverseZ.GetGeneration();
			args.motionVectors = centerMotion->resource.get();
			args.colorOutput = neuralOutput;
			args.colorWidth = a_colorWidth;
			args.colorHeight = a_colorHeight;
			args.guideWidth = rect.inputWidth;
			args.guideHeight = rect.inputHeight;
			args.outputWidth = a_neuralOutputWidth;
			args.outputHeight = a_neuralOutputHeight;
			args.viewportCrop = vendorParams.dlssViewportCrop;
			SetNeuralExecutionContext(args, vendorParams.dlssViewportCrop,
				NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) ?
					std::array<uint32_t, 2>{ colorInputBaseOffsetX + rect.inputOffsetX, rect.inputOffsetY } :
					std::array<uint32_t, 2>{ rect.outputOffsetX, rect.outputOffsetY },
				{ depthInputBaseOffsetX + rect.inputOffsetX, rect.inputOffsetY });
			if (NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement())) {
				args.viewportCrop.fullOutput = args.viewportCrop.fullInput;
				args.viewportCrop.output = args.viewportCrop.input;
			}
			const auto featureUpscaling =
				NeuralRendering::ResolveFeatureUpscaling(
					args.guideWidth, args.guideHeight,
					args.outputWidth, args.outputHeight);
			if (!featureUpscaling)
				return false;
			args.featureUpscaling = *featureUpscaling;
			args.reset = NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement()) || ShouldResetHistoryThisFrame();
			args.tuning = BuildNeuralRenderingTuning(settings);
			args.tuning.depthInverted = args.depthConvention == Depth::Convention::Reversed;
			bool characterEvaluationRequired = true;
			if (!PrepareCharacterSelectionMask(
					settings, eyeIndex, neuralSourceFrame,
					characterEvaluationRequired, args)) {
				return false;
			}
			if (characterEvaluationRequired && !args.computeSubrect.IsValid()) {
				args.computeSubrect = NeuralRendering::BuildCenteredComputeSubrect(
					args.outputWidth, args.outputHeight,
					args.tuning.singleSubrectScale);
			}
			neuralPrepared = true;
			if (neuralResult)
				neuralResult->bypassed = !characterEvaluationRequired;
			if (characterEvaluationRequired && useSubmitNeuralFloatBridge && !neuralBatchArgs) {
				CS_GPU_DETAIL_PASS("NeuralRendering::InputPreparation", args.executionContext.inputPreparation);
				const auto colorSubrect = NeuralRendering::MapComputeSubrect(
					args.computeSubrect,
					args.outputWidth,
					args.outputHeight,
					args.colorWidth,
					args.colorHeight);
				if (!colorSubrect.Fits(args.colorWidth, args.colorHeight) ||
					!foveatedCenterColorOut[eyeIndex] ||
					!foveatedCenterColorOut[eyeIndex]->srv ||
					!submitNeuralFloatColorIn[eyeIndex] ||
					!submitNeuralFloatColorIn[eyeIndex]->resource ||
					!submitNeuralFloatColorIn[eyeIndex]->uav ||
					!DispatchSubmitStageColorRegion(
						foveatedCenterColorOut[eyeIndex]->srv.get(),
						submitNeuralFloatColorIn[eyeIndex]->uav.get(),
						foveatedCenterColorOut[eyeIndex]->desc.Width,
						foveatedCenterColorOut[eyeIndex]->desc.Height,
						colorSubrect.baseX, colorSubrect.baseY,
						colorSubrect.width, colorSubrect.height,
						colorSubrect.width, colorSubrect.height,
						colorSubrect.baseX, colorSubrect.baseY,
						"DLSS NR Submit Float Input")) {
					return false;
				}
			}
			if (useSubmitNeuralFloatBridge)
				args.colorInput = submitNeuralFloatColorIn[eyeIndex]->resource.get();

			if (neuralBatchArgs) {
				*neuralBatchArgs = args;
				return true;
			}
			if (!characterEvaluationRequired) {
				NeuralRendering::CharacterRendering::Instance()
					.ResolveFeature18Disposition(
						args.frameId,
						args.sourceWorldFrame,
						args.generation,
						1u << args.featureSlot,
						0u,
						0u,
						1u << args.featureSlot);
				return false;
			}
			NeuralRendering::RendererApplyOutcome outcome{};
			bool applied = false;
			try {
				const bool beforeDlss = NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement());
				bool ready = BindPreparedActorBlending(args);
				if (ready && beforeDlss) {
					const bool fuseSelection = NeuralRendering::ModelResolution::Required(args) ||
					                           (args.pressureResolutionEnabled && NeuralRendering::Renderer::Instance().ModelResolutionCeiling() < NeuralRendering::kMaximumModelResolutionPercent);
					ready = PrepareReducedResolutionNeuralOutputTarget(eyeIndex, args, fuseSelection);
				}
				applied = ready && NeuralRendering::Renderer::Instance().Apply(args, &outcome);
				if (outcome.spatialHistoryReset)
					RequestHistoryReset();
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (outcome.reconstructionHistoryReset)
					RequestHistoryReset();
#endif
				if (applied && beforeDlss) {
					applied = args.modelOutputSelection ? outcome.WasOutputSelected(args.featureSlot) :
					                                      PrepareReducedResolutionNeuralOutput(eyeIndex, args);
					if (!applied)
						RequestHistoryReset();
				}
			} catch (const std::exception& e) {
				logger::error("[DLSSNR] Unexpected renderer exception; preserving normal DLSS: {}", e.what());
			} catch (...) {
				logger::error("[DLSSNR] Unexpected renderer exception; preserving normal DLSS");
			}
			neuralAttempted = outcome.WasEvaluationAttempted(args.featureSlot);
			const bool neuralEvaluationSucceeded =
				outcome.WasEvaluationSuccessful(args.featureSlot);
			const auto routeRole =
				dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
					NeuralStereoRouteRole::Submit :
					NeuralStereoRouteRole::Main;
			RecordNeuralPassTelemetry(
				routeRole,
				eyeIndex,
				NeuralPhysicalPass::Feature18,
				neuralAttempted,
				neuralEvaluationSucceeded,
				args.frameId);
			if (neuralResult)
				neuralResult->attempted = neuralAttempted;
			NeuralRendering::CharacterRendering::Instance()
				.ResolveFeature18Disposition(
					args.frameId,
					args.sourceWorldFrame,
					args.generation,
					1u << args.featureSlot,
					neuralAttempted || applied ?
						1u << args.featureSlot :
						0u,
					applied ?
						1u << args.featureSlot :
						0u,
					0u);
			return applied;
		};
		const auto commitNeuralOutput = [&]() {
			const uint32_t featureSlot = eyeIndex +
			                             (dlssViewportRole ==
													 Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
												 2u :
												 0u);
			const auto selection = characterVisualIsolation ?
			                           NeuralRendering::CharacterRendering::Instance().GetPreparedSelection(featureSlot, currentFrame,
										   neuralSourceFrame, neuralGeneration, rect.outputWidth, rect.outputHeight) :
			                           NeuralRendering::CharacterPreparedSelection{};
			const auto preparedSubrect = characterVisualIsolation ? selection.computeSubrect :
			                                                        NeuralRendering::BuildCenteredComputeSubrect(rect.outputWidth, rect.outputHeight,
																		settings.neuralRenderingSingleSubrectScale);
			if (!preparedSubrect.Fits(rect.outputWidth, rect.outputHeight))
				return false;
			if (useSubmitNeuralFloatBridge)
				return CommitSubmitNeuralFloatOutput(
					eyeIndex, directNeuralCommit, preparedSubrect);
			if (!directNeuralCommit) {
				if (!foveatedCenterColorOut[eyeIndex] ||
					!foveatedCenterColorOut[eyeIndex]->resource ||
					!foveatedCenterNeuralOut[eyeIndex] ||
					!foveatedCenterNeuralOut[eyeIndex]->resource) {
					return false;
				}
				return CopyNeuralOutputSubrect(
					context, foveatedCenterColorOut[eyeIndex]->resource.get(),
					foveatedCenterNeuralOut[eyeIndex]->resource.get(),
					rect.outputWidth, rect.outputHeight, preparedSubrect);
			}
			return true;
		};

		if (neuralCenterPhase == NeuralCenterPhase::Disabled) {
			if (const auto result = DispatchVendorEyeRegion(a_upscaleMethod, vendorParams); result != FidelityFX::UpscaleResult::Ready)
				return result;
			dlssEvaluated = a_upscaleMethod == UpscaleMethod::kDLSS;
		} else if (neuralCenterPhase == NeuralCenterPhase::Stage) {
			if (NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement())) {
				const bool neuralSubmitted = applyNeuralRendering(
					centerColor->resource.get(),
					rect.inputWidth,
					rect.inputHeight,
					rect.inputWidth,
					rect.inputHeight);
				neuralApplied = neuralSubmitted && !neuralBatchArgs;
			} else if (NeuralRendering::ReplacesDlss(GetNeuralRenderingArrangement())) {
				const bool neuralSubmitted = applyNeuralRendering(
					centerColor->resource.get(),
					rect.inputWidth,
					rect.inputHeight,
					rect.outputWidth,
					rect.outputHeight);
				neuralApplied = neuralSubmitted && !neuralBatchArgs;
			} else {
				if (const auto result = DispatchVendorEyeRegion(a_upscaleMethod, vendorParams); result != FidelityFX::UpscaleResult::Ready)
					return result;
				dlssEvaluated = true;
				const bool neuralSubmitted = applyNeuralRendering(
					foveatedCenterColorOut[eyeIndex]->resource.get(),
					rect.outputWidth,
					rect.outputHeight,
					rect.outputWidth,
					rect.outputHeight);
				neuralApplied = neuralSubmitted && !neuralBatchArgs;
			}
		} else if (NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement())) {
			if (neuralEyeApplied && neuralResourcesReady)
				vendorParams.colorIn = foveatedCenterNeuralSelected[eyeIndex]->resource.get();
			if (const auto result = DispatchVendorEyeRegion(a_upscaleMethod, vendorParams); result != FidelityFX::UpscaleResult::Ready)
				return result;
			dlssEvaluated = true;
			neuralApplied = neuralEyeApplied;
		} else if (NeuralRendering::ReplacesDlss(GetNeuralRenderingArrangement())) {
			if (neuralEyeApplied && neuralResourcesReady) {
				if ((useSubmitNeuralFloatBridge || !characterVisualIsolation) &&
					!commitNeuralOutput()) {
					return FidelityFX::UpscaleResult::Failed;
				}
				neuralApplied = true;
			} else {
				if (const auto result = DispatchVendorEyeRegion(a_upscaleMethod, vendorParams); result != FidelityFX::UpscaleResult::Ready)
					return result;
				dlssEvaluated = true;
			}
		} else {
			if (neuralEyeApplied && neuralResourcesReady) {
				if ((useSubmitNeuralFloatBridge || !characterVisualIsolation) &&
					!commitNeuralOutput()) {
					return FidelityFX::UpscaleResult::Failed;
				}
				neuralApplied = true;
			} else {
				// Per-eye direct evaluation may have committed only one eye. Restore
				// the complete pair to normal DLSS before the caller composites it.
				if (neuralDirectOutputMayNeedRestore && !useSubmitNeuralFloatBridge) {
					const auto result = DispatchVendorEyeRegion(a_upscaleMethod, vendorParams);
					if (result != FidelityFX::UpscaleResult::Ready)
						return result;
				}
				dlssEvaluated = true;
			}
		}

		if (neuralResult) {
			neuralResult->prepared = neuralPrepared;
			neuralResult->applied = neuralApplied;
			neuralResult->dlssEvaluated = dlssEvaluated;
		}

		if (trackSubmitStageDLSSCenter) {
			if (neuralCenterPhase == NeuralCenterPhase::Stage) {
				centerKey.ready = false;
				centerKey.stageTelemetryReady = true;
				centerKey.neuralAttempted = neuralAttempted;
				centerKey.neuralApplied = neuralApplied;
				centerKey.dlssEvaluated = dlssEvaluated;
				centerState = centerKey;
			} else {
				centerKey.neuralAttempted =
					(hasStagedSubmitTelemetry && centerState.neuralAttempted) || neuralAttempted;
				centerKey.neuralApplied = neuralApplied;
				centerKey.dlssEvaluated =
					(hasStagedSubmitTelemetry && centerState.dlssEvaluated) || dlssEvaluated;
				centerState = centerKey;
			}
		}
	}
	if (!foveatedCenterColorOut[eyeIndex] || !foveatedCenterColorOut[eyeIndex]->resource || !foveatedCenterColorOut[eyeIndex]->srv)
		return FidelityFX::UpscaleResult::Failed;
	if (!compositeCenter)
		return FidelityFX::UpscaleResult::Ready;
	if (!vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->uav || !vrIntermediateColorOut[eyeIndex]->resource)
		return FidelityFX::UpscaleResult::Failed;

	if (!outputUAV)
		outputUAV = vrIntermediateColorOut[eyeIndex]->uav.get();
	ID3D11ShaderResourceView* centerSRV = foveatedCenterColorOut[eyeIndex]->srv.get();
	CharacterCompositeInputs characterComposite{};
	const bool neuralAppliedForComposite =
		neuralResult && neuralResult->applied;
	if (characterVisualIsolation && neuralAppliedForComposite) {
		bool compositeInputsReady = false;
		if (useSubmitNeuralFloatBridge) {
			compositeInputsReady = ResolveSubmitCharacterCompositeInputs(
				eyeIndex, currentFrame, neuralSourceFrame, neuralGeneration,
				rect.outputWidth, rect.outputHeight,
				centerSRV, characterComposite);
		} else {
			compositeInputsReady = ResolveCharacterCompositeInputs(
				eyeIndex, dlssViewportRole, currentFrame,
				neuralSourceFrame, neuralGeneration,
				rect.outputWidth, rect.outputHeight,
				centerSRV, characterComposite);
		}
		if (!compositeInputsReady) {
			static bool loggedCharacterCompositeFallback = false;
			LogWarnOnceFmt(
				loggedCharacterCompositeFallback,
				"[DLSSNR][Character] Eye {} visual-isolation resources were lost; preserving normal DLSS",
				eyeIndex);
			if (neuralResult)
				neuralResult->applied = false;
			RequestHistoryReset();
			return FidelityFX::UpscaleResult::Failed;
		}
		centerSRV = characterComposite.center;
	}
	if (useSubmitNeuralFloatBridge && neuralAppliedForComposite &&
		!characterVisualIsolation) {
		if (!submitNeuralFloatColorOut[eyeIndex] ||
			!submitNeuralFloatColorOut[eyeIndex]->srv) {
			return FidelityFX::UpscaleResult::Failed;
		}
		centerSRV = submitNeuralFloatColorOut[eyeIndex]->srv.get();
	}
	const float centerBlendFeather = std::isfinite(centerFeather) ?
	                                     ClampFoveatedBlendFeather(centerFeather) :
	                                     FoveatedCommon::kCenterFeather;

	const auto routeRole =
		dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
			NeuralStereoRouteRole::Submit :
			NeuralStereoRouteRole::Main;
	RecordNeuralPassTelemetry(
		routeRole,
		eyeIndex,
		NeuralPhysicalPass::CenterBlend,
		true,
		false,
		currentFrame);
	auto blendVisibleOutput =
		foveatedRectCache.Plan().eyes[eyeIndex].output;
	FoveatedRegionPlan::Rect partialNeuralOutput{};
	ID3D11ShaderResourceView* partialBaseline = nullptr;
	if (neuralAppliedForComposite && useSubmitNeuralFloatBridge &&
		!characterVisualIsolation) {
		const auto computeSubrect = NeuralRendering::BuildCenteredComputeSubrect(
			rect.outputWidth, rect.outputHeight,
			settings.neuralRenderingSingleSubrectScale);
		if (computeSubrect.Area() !=
			static_cast<std::uint64_t>(rect.outputWidth) * rect.outputHeight) {
			const auto neuralOutput = RestrictVisibleOutputToComputeSubrect(
				blendVisibleOutput, rect, computeSubrect);
			if (!neuralOutput.IsValid())
				return FidelityFX::UpscaleResult::Failed;
			if (!settings.foveatedPeripheryMaskVisualization && !characterComposite.mask &&
				!characterComposite.baseline && !characterComposite.providerBlending &&
				FoveatedBlendPolicy::CanFusePartialNeural(UsesFullImageFoveatedBlend(), centerBlendFeather)) {
				partialNeuralOutput = neuralOutput;
				partialBaseline = foveatedCenterColorOut[eyeIndex]->srv.get();
			} else {
				if (!DispatchFoveatedBlendPass(
						foveatedCenterColorOut[eyeIndex]->srv.get(), outputUAV,
						outputWidthPerEye, outputHeight, rect,
						blendVisibleOutput, centerScale, centerHorizontalScale,
						centerOffset, centerBlendFeather)) {
					return FidelityFX::UpscaleResult::Failed;
				}
				blendVisibleOutput = neuralOutput;
			}
		}
	}
	const auto compositeTiming = neuralAppliedForComposite ? CaptureNeuralStage(routeRole, eyeIndex,
																 currentFrame, neuralSourceFrame, neuralGeneration, "composite") :
	                                                         Util::PassTimingHandle{};
	const bool blended = [&]() {
		CS_GPU_DETAIL_PASS("NeuralRendering::CapturedComposite", compositeTiming);
		return DispatchFoveatedBlendPass(
			centerSRV,
			outputUAV,
			outputWidthPerEye,
			outputHeight,
			rect,
			blendVisibleOutput,
			centerScale,
			centerHorizontalScale,
			centerOffset,
			centerBlendFeather,
			0,
			partialBaseline ? partialBaseline : characterComposite.baseline,
			characterComposite.mask.Get(), 0u, false,
			characterComposite.mask ? &characterComposite.maskSupport : nullptr, characterComposite.providerBlending,
			partialBaseline ? &partialNeuralOutput : nullptr);
	}();
	if (blended) {
		RecordNeuralStageWork(compositeTiming, static_cast<uint64_t>(blendVisibleOutput.Width()) * blendVisibleOutput.Height());
		RecordNeuralPassTelemetry(
			routeRole,
			eyeIndex,
			NeuralPhysicalPass::CenterBlend,
			false,
			true,
			currentFrame);
	}
	return blended ? FidelityFX::UpscaleResult::Ready : FidelityFX::UpscaleResult::Failed;
}

FidelityFX::UpscaleResult Upscaling::DispatchFoveatedVendorCenterStereo(UpscaleMethod a_upscaleMethod, const std::array<FoveatedEyeDispatchParams, 2>& params, bool a_neuralRouteAllowed, bool& neuralPairApplied, std::array<NeuralCenterDispatchResult, 2>* neuralResults) noexcept
{
	neuralPairApplied = false;
	std::array<NeuralCenterDispatchResult, 2> results{};
	std::array<NeuralRendering::RendererApplyArgs, 2> neuralBatchArgs{};
	auto resolveAbortedCharacterPreparations = ScopeExit([&]() noexcept {
		ResolveAbortedCharacterFeature18Preparations(results, neuralBatchArgs);
	});
	const bool batchedStereo = settings.neuralRenderingBatchedStereo;
	const bool directCommit = params.front().neuralDirectCommit;
	const auto publishResults = [&]() noexcept {
		if (neuralResults)
			*neuralResults = results;
	};
	const auto failStereoTransaction = [&]() noexcept {
		try {
			UnbindUpscalingResources();
		} catch (...) {
		}
		RequestHistoryReset();
		publishResults();
		neuralPairApplied = false;
	};
	try {
		if (params.back().neuralDirectCommit != directCommit) {
			publishResults();
			return FidelityFX::UpscaleResult::Failed;
		}
		if (!foveatedRectCache.Plan().IsValid()) {
			publishResults();
			return FidelityFX::UpscaleResult::Failed;
		}

		auto dispatchPhase = [&](
								 uint32_t eyeIndex,
								 NeuralCenterPhase phase,
								 bool eyeApplied,
								 bool eyeBypassed,
								 bool directOutputMayNeedRestore) {
			const auto& eyeParams = params[eyeIndex];
			const auto& eyePlan = foveatedRectCache.Plan().eyes[eyeIndex];
			NeuralCenterDispatchResult phaseResult{};
			const auto dispatched = DispatchSingleFoveatedVendorEye(
				a_upscaleMethod,
				eyeIndex,
				eyeParams.centerColorInput,
				eyeParams.centerDepthInput,
				eyeParams.centerMotionVectorsInput,
				eyeParams.centerReactiveMaskInput,
				eyeParams.centerTransparencyMaskInput,
				eyeParams.outputWidthPerEye,
				eyeParams.outputHeight,
				eyeParams.inputWidthPerEye,
				eyeParams.inputHeight,
				eyeParams.centerScale,
				eyeParams.centerHorizontalScale,
				eyePlan.centerOffset,
				eyeParams.centerBlendFeather,
				eyeParams.centerColorInputBaseOffsetX,
				eyeParams.centerDepthInputBaseOffsetX,
				eyeParams.centerAuxInputBaseOffsetX,
				eyeParams.outputUAV,
				eyeParams.dlssViewportRole,
				eyeParams.submitSourceSubresource,
				eyeParams.submitSourceBoxValid ? &eyeParams.submitSourceBox : nullptr,
				false,
				phase,
				eyeApplied,
				&phaseResult,
				phase == NeuralCenterPhase::Disabled ? false : directCommit,
				directOutputMayNeedRestore,
				phase == NeuralCenterPhase::Disabled ?
					nullptr :
					&neuralBatchArgs[eyeIndex],
				eyeParams.neuralSourceFrame,
				eyeParams.neuralGeneration);
			auto& result = results[eyeIndex];
			result.requested = result.requested || phaseResult.requested;
			result.attempted = result.attempted || phaseResult.attempted;
			result.prepared = result.prepared || phaseResult.prepared;
			result.bypassed = phase == NeuralCenterPhase::Resolve ?
			                      eyeBypassed :
			                      (result.bypassed || phaseResult.bypassed);
			result.applied = phase == NeuralCenterPhase::Resolve ?
			                     phaseResult.applied :
			                     (result.applied || phaseResult.applied);
			result.dlssEvaluated = result.dlssEvaluated || phaseResult.dlssEvaluated;
			return dispatched;
		};

		const bool neuralRouteRequested =
			a_neuralRouteAllowed &&
			a_upscaleMethod == UpscaleMethod::kDLSS &&
			IsNeuralRenderingRequested() &&
			GetLatchedNeuralRenderingInsertionPoint() ==
				NeuralRendering::InsertionPoint::UpscaledCenter &&
			!IsNeuralRenderingInsertionTransitionBlocked() &&
			!IsNeuralRenderingFrameGenerationBlocked();
		if (!neuralRouteRequested) {
			for (uint32_t eye = 0; eye < params.size(); ++eye) {
				if (const auto dispatched = dispatchPhase(
						eye, NeuralCenterPhase::Disabled, false, false, false);
					dispatched != FidelityFX::UpscaleResult::Ready) {
					publishResults();
					return dispatched;
				}
			}
			publishResults();
			return FidelityFX::UpscaleResult::Ready;
		}

		for (uint32_t eye = 0; eye < params.size(); ++eye) {
			if (const auto dispatched = dispatchPhase(
					eye, NeuralCenterPhase::Stage, false, false, false);
				dispatched != FidelityFX::UpscaleResult::Ready) {
				RequestHistoryReset();
				publishResults();
				return dispatched;
			}
		}
		const auto neuralEvaluation = EvaluatePreparedNeuralStereo(
			*this,
			results,
			neuralBatchArgs,
			batchedStereo,
			NeuralStereoRouteRole::Main);
		neuralPairApplied = neuralEvaluation.pairApplied;
		const bool directOutputMayNeedRestore =
			directCommit &&
			BuildNeuralCenterEyeMask(
				results, &NeuralCenterDispatchResult::attempted) != 0;
		for (uint32_t eye = 0; eye < params.size(); ++eye) {
			const uint32_t eyeBit = 1u << eye;
			if (const auto dispatched = dispatchPhase(
					eye, NeuralCenterPhase::Resolve,
					(neuralEvaluation.successfulEyeMask & eyeBit) != 0,
					(neuralEvaluation.bypassedEyeMask & eyeBit) != 0,
					directOutputMayNeedRestore);
				dispatched != FidelityFX::UpscaleResult::Ready) {
				RequestHistoryReset();
				publishResults();
				return dispatched;
			}
		}
		neuralPairApplied = neuralEvaluation.pairApplied;

		publishResults();
		return FidelityFX::UpscaleResult::Ready;
	} catch (const std::exception& e) {
		failStereoTransaction();
		static bool loggedStereoCenterException = false;
		bool deviceRemoved = false;
		try {
			deviceRemoved = MarkSubmitStageDeviceLostIfNeeded(
				e,
				"foveated stereo center transaction");
		} catch (...) {
		}
		if (!deviceRemoved) {
			try {
				LogWarnOnce(
					loggedStereoCenterException,
					"[Upscaling] Foveated stereo center transaction threw; failing the complete pair closed",
					e);
			} catch (...) {
			}
		}
		return FidelityFX::UpscaleResult::Failed;
	} catch (...) {
		failStereoTransaction();
		static bool loggedStereoCenterException = false;
		bool deviceRemoved = false;
		try {
			deviceRemoved = MarkSubmitStageDeviceLostIfDeviceRemoved(
				"foveated stereo center transaction");
		} catch (...) {
		}
		if (!deviceRemoved) {
			try {
				LogWarnOnce(
					loggedStereoCenterException,
					"[Upscaling] Foveated stereo center transaction threw; failing the complete pair closed");
			} catch (...) {
			}
		}
		return FidelityFX::UpscaleResult::Failed;
	}
}

bool Upscaling::CanDiscardFoveatedPresentationExterior()
{
	if (!globals::game::isVR || !settings.foveatedVendorDispatch || settings.foveatedPeripheryMaskVisualization)
		return false;
	const auto& regionPlan = foveatedRectCache.Plan();
	const float visibleScale = regionPlan.peripheryTAAOuterScale > 0.0f ? regionPlan.peripheryTAAOuterScale : regionPlan.centerScale;
	if (!regionPlan.IsValid() || !regionPlan.isVR || !FoveatedCommon::IsActiveCoverage(visibleScale))
		return false;
	return !IsNeuralRenderingRequested() ||
	       (NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly,
				globals::game::isVR, settings.neuralRenderingRenderscaleFov) &&
			GetNeuralRenderingInsertionPoint() != NeuralRendering::InsertionPoint::FinalLdrPreUi &&
			GetLatchedNeuralRenderingInsertionPoint() != NeuralRendering::InsertionPoint::FinalLdrPreUi);
}

bool Upscaling::DispatchFoveatedExteriorBands(const FoveatedEyeDispatchParams& params,
	ID3D11UnorderedAccessView* output, const FoveatedRegionPlan::Rect& hole,
	const FoveatedRegionPlan::Rect& protectedOuter)
{
	if (!UpscalingTextures::ValidExtent(params.outputWidthPerEye, params.outputHeight) ||
		!hole.IsValid() || hole.maxX > params.outputWidthPerEye || hole.maxY > params.outputHeight ||
		!protectedOuter.IsValid() || protectedOuter.maxX > params.outputWidthPerEye || protectedOuter.maxY > params.outputHeight)
		return false;
	const auto bands = FoveatedExterior::Bands::Build(params.outputWidthPerEye, params.outputHeight, hole);
	if (!bands.GroupCount())
		return true;
	auto* shader = GetFoveatedPeripheryCS();
	auto* context = globals::d3d::context;
	auto* deferred = globals::deferred;
	if (!shader || !context || !deferred || !deferred->linearSampler || !output || !foveatedPeripheryCB ||
		!params.peripherySourceSRV || !params.peripherySourceWidth || !params.peripherySourceHeight)
		return false;

	FoveatedPeripheryCB cb{};
	cb.outputDim = { static_cast<float>(params.outputWidthPerEye), static_cast<float>(params.outputHeight) };
	cb.invOutputDim = { 1.0f / cb.outputDim.x, 1.0f / cb.outputDim.y };
	cb.invSourceDim = { 1.0f / params.peripherySourceWidth, 1.0f / params.peripherySourceHeight };
	const auto source = FoveatedRegionPlan::ClampNormalizedTextureRegion(params.peripherySourceScaleX,
		params.peripherySourceScaleY, params.peripherySourceOffsetX, params.peripherySourceOffsetY);
	cb.sourceScale = source.scale;
	cb.sourceOffset = source.offset;
	cb.jitter = GetJitterForDispatch();
	cb.exteriorRects = bands.rectangles;
	cb.exteriorGroupEnds = bands.groupEnds;
	cb.exteriorDispatch = { bands.groupsPerRow, bands.GroupCount(), params.discardExterior ? 1u : 0u, 0u };
	const auto padding = FoveatedExterior::RectangularSupportPadding(params.outputWidthPerEye,
		params.outputHeight, params.exteriorSupportPadding);
	const auto support = FoveatedRegionPlan::ExpandRect(protectedOuter, padding,
		params.outputWidthPerEye, params.outputHeight);
	cb.exteriorSupport = { support.minX, support.minY, support.maxX, support.maxY };
	foveatedPeripheryCB->Update(cb);

	ID3D11Buffer* buffer = foveatedPeripheryCB->CB();
	ID3D11ShaderResourceView* sourceView = params.peripherySourceSRV;
	ID3D11SamplerState* sampler = deferred->linearSampler;
	auto releaseBindings = ScopeExit([&] {
		ID3D11Buffer* noBuffer = nullptr;
		ID3D11ShaderResourceView* noSource = nullptr;
		ID3D11UnorderedAccessView* noOutput = nullptr;
		ID3D11SamplerState* noSampler = nullptr;
		context->CSSetConstantBuffers(0, 1, &noBuffer);
		context->CSSetShaderResources(0, 1, &noSource);
		context->CSSetUnorderedAccessViews(0, 1, &noOutput, nullptr);
		context->CSSetSamplers(0, 1, &noSampler);
		context->CSSetShader(nullptr, nullptr, 0);
	});
	context->CSSetShader(shader, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &buffer);
	context->CSSetShaderResources(0, 1, &sourceView);
	context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
	context->CSSetSamplers(0, 1, &sampler);
	CS_GPU_PASS("Upscaling::FoveatedExterior");
	context->Dispatch(bands.groupsPerRow, bands.rows, 1);
	return true;
}

void Upscaling::ConfigureFoveatedPeripherySourceRegion(FoveatedEyeDispatchParams& params, const eastl::unique_ptr<Texture2D>& sourceTexture, uint32_t validWidth, uint32_t validHeight) const
{
	params.peripherySourceSRV = sourceTexture && sourceTexture->srv ? sourceTexture->srv.get() : nullptr;

	const uint32_t textureWidth = sourceTexture ? sourceTexture->desc.Width : 0u;
	const uint32_t textureHeight = sourceTexture ? sourceTexture->desc.Height : 0u;
	params.peripherySourceWidth = textureWidth ? textureWidth : validWidth;
	params.peripherySourceHeight = textureHeight ? textureHeight : validHeight;

	const auto sourceRegion = FoveatedRegionPlan::BuildTopLeftValidTextureRegion(validWidth, validHeight, params.peripherySourceWidth, params.peripherySourceHeight);
	params.peripherySourceScaleX = sourceRegion.scale.x;
	params.peripherySourceScaleY = sourceRegion.scale.y;
	params.peripherySourceOffsetX = sourceRegion.offset.x;
	params.peripherySourceOffsetY = sourceRegion.offset.y;
}

ID3D11ShaderResourceView* Upscaling::BorrowPeripheryTAADepth(UpscaleMethod method, uint32_t eyeIndex, uint32_t width, uint32_t height) const
{
	if (eyeIndex >= 2 || (method != UpscaleMethod::kFSR && method != UpscaleMethod::kDLSS))
		return nullptr;

	// FSR's typed encode preserves device depth. DLSS owns the separate raw guide.
	const auto* depth = method == UpscaleMethod::kFSR ? vrIntermediateLinearDepth[eyeIndex].get() : vrIntermediateDepth[eyeIndex].get();
	return IsVRDepthEncodeTargetValid(depth, width, height) ? depth->srv.get() : nullptr;
}

FidelityFX::UpscaleResult Upscaling::DispatchFoveatedVendorEyeComposite(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, const FoveatedEyeDispatchParams& params, NeuralCenterDispatchResult* neuralResult)
{
	if (!globals::game::isVR || eyeIndex >= 2)
		return FidelityFX::UpscaleResult::Failed;
	if (!SupportsFoveatedVendorDispatch(a_upscaleMethod))
		return FidelityFX::UpscaleResult::Failed;
	if (!params.inputWidthPerEye || !params.inputHeight || !params.outputWidthPerEye || !params.outputHeight)
		return FidelityFX::UpscaleResult::Failed;
	if (!params.peripherySourceSRV || !params.peripherySourceWidth || !params.peripherySourceHeight)
		return FidelityFX::UpscaleResult::Failed;

	auto state = globals::state;
	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!state || !context || !deferred || !deferred->linearSampler)
		return FidelityFX::UpscaleResult::Failed;

	if (!vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->uav || !vrIntermediateColorOut[eyeIndex]->resource)
		return FidelityFX::UpscaleResult::Failed;

	if (!params.visualizeMask &&
		(!params.centerColorInput || !params.centerDepthInput || !params.centerMotionVectorsInput ||
			!params.centerReactiveMaskInput || !params.centerTransparencyMaskInput)) {
		return FidelityFX::UpscaleResult::Failed;
	}

	PeripheryTAA::Views historyViews{};
	ID3D11ShaderResourceView* peripheryDepth = nullptr;
	if (params.usePeripheryTAA) {
		peripheryDepth = BorrowPeripheryTAADepth(a_upscaleMethod, eyeIndex, params.inputWidthPerEye, params.inputHeight);
		if (!peripheryDepth)
			return FidelityFX::UpscaleResult::Failed;
		peripheryHistory.BeginEyeWrite(eyeIndex);
		historyViews = peripheryHistory.Borrow(eyeIndex, params.peripheryTAAHistoryReadIndex, params.peripheryTAAHistoryWriteIndex);
		if (!vrIntermediateColorIn[eyeIndex] || !vrIntermediateColorIn[eyeIndex]->srv ||
			!vrIntermediateMotionVectors[eyeIndex] || !vrIntermediateMotionVectors[eyeIndex]->srv ||
			!vrIntermediateReactiveMask[eyeIndex] || !vrIntermediateReactiveMask[eyeIndex]->srv ||
			!vrIntermediateTransparencyMask[eyeIndex] || !vrIntermediateTransparencyMask[eyeIndex]->srv ||
			!historyViews.Valid()) {
			return FidelityFX::UpscaleResult::Failed;
		}
	}

	const auto& regionPlan = foveatedRectCache.Plan();
	if (!regionPlan.IsValid() || eyeIndex >= regionPlan.eyes.size())
		return FidelityFX::UpscaleResult::Failed;
	const auto& eyePlan = regionPlan.eyes[eyeIndex];
	if (!eyePlan.IsValid())
		return FidelityFX::UpscaleResult::Failed;

	const float2 centerOffset = eyePlan.centerOffset;
	const float taaOuterScale = params.usePeripheryTAA ? regionPlan.peripheryTAAOuterScale : 0.0f;
	const auto& underlayHole = eyePlan.centerUnderlayHoleOutput;
	const bool hasCenterUnderlayHole = underlayHole.IsValid();
	const auto& taaOuter = eyePlan.peripheryTAAOuterOutput;
	const bool hasTaaOuterRegion = params.usePeripheryTAA && taaOuter.IsValid();
	const auto& taaDispatch = eyePlan.peripheryTAAHistoryOutput.IsValid() ?
	                              eyePlan.peripheryTAAHistoryOutput :
	                              eyePlan.peripheryTAAOuterOutput;

	float4x4 currentViewProjInverse{};
	float4x4 previousViewProj{};
	float4 currentCameraPosAdjust{};
	float4 previousCameraPosAdjust{};
	if (params.usePeripheryTAA) {
		const auto* temporalSnapshot = GetSubmitTemporalSnapshotForDispatch();
		currentViewProjInverse = (temporalSnapshot ? temporalSnapshot->eyes[eyeIndex].viewProjectionUnjittered : globals::game::frameBufferCached.GetCameraViewProjUnjittered(eyeIndex)).Invert();
		previousViewProj = temporalSnapshot ? temporalSnapshot->eyes[eyeIndex].previousViewProjectionUnjittered : globals::game::frameBufferCached.GetCameraPreviousViewProjUnjittered(eyeIndex);
		currentCameraPosAdjust = temporalSnapshot ? temporalSnapshot->eyes[eyeIndex].position : globals::game::frameBufferCached.GetCameraPosAdjust(eyeIndex);
		previousCameraPosAdjust = temporalSnapshot ? temporalSnapshot->eyes[eyeIndex].previousPosition : globals::game::frameBufferCached.GetCameraPreviousPosAdjust(eyeIndex);
	}

	ID3D11UnorderedAccessView* outputColorUAV = params.outputUAV ? params.outputUAV : vrIntermediateColorOut[eyeIndex]->uav.get();
	const auto& centerRect = foveatedRectCache.Rect(eyeIndex);
	auto& centerOutput = foveatedCenterColorOut[eyeIndex];
	const bool useSubmitNeuralFloatOutput =
		params.centerAlreadyPrepared &&
		NeuralRendering::UsesSubmitNeuralFloatBridge(
			params.dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter,
			neuralResult && neuralResult->applied, GetNeuralRenderingArrangement());
	const bool isolateCharacterOutput =
		params.centerAlreadyPrepared && neuralResult && neuralResult->applied &&
		UsesCharacterVisualIsolation(settings) &&
		NeuralRendering::RunsAfterDlss(GetNeuralRenderingArrangement());
	const Texture2D* preparedCenter = nullptr;
	if (params.centerAlreadyPrepared && !params.visualizeMask) {
		if (!centerOutput || !centerOutput->srv || !centerRect.outputWidth || !centerRect.outputHeight)
			return FidelityFX::UpscaleResult::Failed;
		preparedCenter = centerOutput.get();
		if (useSubmitNeuralFloatOutput && !isolateCharacterOutput) {
			preparedCenter = submitNeuralFloatColorOut[eyeIndex].get();
			if (!preparedCenter || !preparedCenter->resource || !preparedCenter->srv)
				return FidelityFX::UpscaleResult::Failed;
		}
	}
	const auto routeRole = params.dlssViewportRole == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter ?
	                           NeuralStereoRouteRole::Submit :
	                           NeuralStereoRouteRole::Main;
	const uint32_t frame = state->frameCount;
	const auto dispatchPreparedComposite = [&](auto&& dispatch, uint64_t pixels) {
		const auto capture = neuralResult && neuralResult->applied ?
		                         CaptureNeuralStage(routeRole, eyeIndex, frame, params.neuralSourceFrame, params.neuralGeneration, "composite") :
		                         Util::PassTimingHandle{};
		const bool composited = [&]() {
			CS_GPU_DETAIL_PASS("NeuralRendering::CapturedComposite", capture);
			return dispatch();
		}();
		if (composited) {
			RecordNeuralStageWork(capture, pixels);
			RecordNeuralPassTelemetry(routeRole, eyeIndex, NeuralPhysicalPass::CenterBlend, false, true, frame);
		}
		return composited;
	};
	// Fusion samples the entire centre and has neither full-image weighting nor selection overlays.
	const bool fusePreparedCenter =
		preparedCenter && !isolateCharacterOutput &&
		(!IsNeuralRenderingRequested() || NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(),
											  settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov)) &&
		(!neuralResult || !neuralResult->applied ||
			(settings.neuralRenderingSingleSubrectScale == 1.0f && settings.neuralRenderingCentralAreaPercent == 100 &&
				!UsesCharacterVisualIsolation(settings))) &&
		preparedCenter->resource && preparedCenter->desc.Width == centerRect.outputWidth &&
		preparedCenter->desc.Height == centerRect.outputHeight &&
		eyePlan.output.minX == centerRect.outputOffsetX && eyePlan.output.minY == centerRect.outputOffsetY &&
		eyePlan.output.Width() == centerRect.outputWidth && eyePlan.output.Height() == centerRect.outputHeight &&
		eyePlan.output.maxX <= params.outputWidthPerEye && eyePlan.output.maxY <= params.outputHeight;
	if (!params.usePeripheryTAA && !params.visualizeMask && (!params.centerAlreadyPrepared || fusePreparedCenter)) {
		if (!params.centerAlreadyPrepared) {
			const auto centerResult = DispatchSingleFoveatedVendorEye(
				a_upscaleMethod,
				eyeIndex,
				params.centerColorInput,
				params.centerDepthInput,
				params.centerMotionVectorsInput,
				params.centerReactiveMaskInput,
				params.centerTransparencyMaskInput,
				params.outputWidthPerEye,
				params.outputHeight,
				params.inputWidthPerEye,
				params.inputHeight,
				params.centerScale,
				params.centerHorizontalScale,
				centerOffset,
				params.centerBlendFeather,
				params.centerColorInputBaseOffsetX,
				params.centerDepthInputBaseOffsetX,
				params.centerAuxInputBaseOffsetX,
				outputColorUAV,
				params.dlssViewportRole,
				params.submitSourceSubresource,
				params.submitSourceBoxValid ? &params.submitSourceBox : nullptr,
				false);
			if (centerResult != FidelityFX::UpscaleResult::Ready)
				return centerResult;
		}

		const auto composite = [&]() {
			if (!centerOutput || !centerOutput->srv)
				return false;
			return DispatchFoveatedSpatialComposite(
				params.peripherySourceSRV,
				params.centerAlreadyPrepared ? preparedCenter->srv.get() : centerOutput->srv.get(),
				outputColorUAV,
				params.peripherySourceWidth,
				params.peripherySourceHeight,
				params.outputWidthPerEye,
				params.outputHeight,
				centerRect,
				params.peripherySourceScaleX,
				params.peripherySourceScaleY,
				params.peripherySourceOffsetX,
				params.peripherySourceOffsetY,
				params.centerScale,
				params.centerHorizontalScale,
				centerOffset,
				params.centerBlendFeather,
				params.discardExterior,
				params.exteriorSupportPadding);
		};
		if (params.centerAlreadyPrepared)
			RecordNeuralPassTelemetry(routeRole, eyeIndex, NeuralPhysicalPass::CenterBlend, true, false, frame);
		const bool composited = params.centerAlreadyPrepared ?
		                            dispatchPreparedComposite(composite, static_cast<uint64_t>(params.outputWidthPerEye) * params.outputHeight) :
		                            composite();
		return composited ? FidelityFX::UpscaleResult::Ready : FidelityFX::UpscaleResult::Failed;
	}

	bool peripheryBindingsBound = false;
	auto bindPeripheryBindings = [&]() -> bool {
		if (peripheryBindingsBound)
			return true;

		auto* peripheryShader = GetFoveatedPeripheryCS();
		if (!peripheryShader || !foveatedPeripheryCB || !params.peripherySourceSRV || !outputColorUAV)
			return false;

		ID3D11Buffer* cb = foveatedPeripheryCB->CB();
		ID3D11SamplerState* samplers[1] = { deferred->linearSampler };
		ID3D11ShaderResourceView* srvs[1] = { params.peripherySourceSRV };
		ID3D11UnorderedAccessView* uavs[1] = { outputColorUAV };
		context->CSSetShader(peripheryShader, nullptr, 0);
		context->CSSetConstantBuffers(0, 1, &cb);
		context->CSSetSamplers(0, 1, samplers);
		context->CSSetShaderResources(0, 1, srvs);
		context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		peripheryBindingsBound = true;
		return true;
	};

	auto unbindPeripheryBindings = [&]() {
		if (!peripheryBindingsBound)
			return;

		ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
		ID3D11UnorderedAccessView* nullUAV[1] = { nullptr };
		ID3D11SamplerState* nullSampler[1] = { nullptr };
		ID3D11Buffer* nullCB[1] = { nullptr };
		context->CSSetShaderResources(0, 1, nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);
		context->CSSetSamplers(0, 1, nullSampler);
		context->CSSetConstantBuffers(0, 1, nullCB);
		context->CSSetShader(nullptr, nullptr, 0);
		peripheryBindingsBound = false;
	};

	auto dispatchPeripheryBand = [&](uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight) -> bool {
		if (!dispatchWidth || !dispatchHeight)
			return true;
		if (!bindPeripheryBindings())
			return false;

		return DispatchFoveatedPeripheryPass(
			params.peripherySourceSRV,
			outputColorUAV,
			params.peripherySourceWidth,
			params.peripherySourceHeight,
			params.outputWidthPerEye,
			params.outputHeight,
			outputOffsetX,
			outputOffsetY,
			dispatchWidth,
			dispatchHeight,
			params.centerScale,
			params.centerHorizontalScale,
			true,
			params.peripherySourceScaleX,
			params.peripherySourceScaleY,
			params.peripherySourceOffsetX,
			params.peripherySourceOffsetY,
			centerOffset.x,
			centerOffset.y,
			params.visualizeMask, eyeIndex);
	};

	auto dispatchPeripheryTAA = [&](ID3D11ShaderResourceView* tileListSRV, uint32_t tileCount, uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight) -> bool {
		return DispatchPeripheryTAAPass(
			vrIntermediateColorIn[eyeIndex]->srv.get(),
			peripheryDepth,
			vrIntermediateMotionVectors[eyeIndex]->srv.get(),
			vrIntermediateReactiveMask[eyeIndex]->srv.get(),
			vrIntermediateTransparencyMask[eyeIndex]->srv.get(),
			historyViews.color,
			historyViews.velocity,
			historyViews.lock,
			outputColorUAV,
			historyViews.nextColor,
			historyViews.nextVelocity,
			historyViews.nextLock,
			tileListSRV,
			tileCount,
			params.inputWidthPerEye,
			params.inputHeight,
			params.outputWidthPerEye,
			params.outputHeight,
			regionPlan.eyes[eyeIndex].peripheryTAAHistoryOutput,
			outputOffsetX,
			outputOffsetY,
			dispatchWidth,
			dispatchHeight,
			currentViewProjInverse,
			previousViewProj,
			currentCameraPosAdjust,
			previousCameraPosAdjust,
			params.resetPeripheryTAA,
			params.centerScale,
			params.centerHorizontalScale,
			centerOffset.x,
			centerOffset.y,
			params.peripherySourceScaleX,
			params.peripherySourceScaleY,
			params.peripherySourceOffsetX,
			params.peripherySourceOffsetY,
			params.discardExterior,
			params.exteriorSupportPadding);
	};

	auto dispatchPeripheryTAABand = [&](uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight) -> bool {
		if (!dispatchWidth || !dispatchHeight)
			return true;
		return dispatchPeripheryTAA(nullptr, 0, outputOffsetX, outputOffsetY, dispatchWidth, dispatchHeight);
	};

	auto dispatchRectMinusHole = [&](uint32_t outerMinX, uint32_t outerMinY, uint32_t outerMaxX, uint32_t outerMaxY, uint32_t holeMinX, uint32_t holeMinY, uint32_t holeMaxX, uint32_t holeMaxY, auto&& dispatchBand) -> bool {
		if (outerMaxX <= outerMinX || outerMaxY <= outerMinY)
			return true;

		const uint32_t clampedHoleMinX = std::clamp(holeMinX, outerMinX, outerMaxX);
		const uint32_t clampedHoleMaxX = std::clamp(holeMaxX, outerMinX, outerMaxX);
		const uint32_t clampedHoleMinY = std::clamp(holeMinY, outerMinY, outerMaxY);
		const uint32_t clampedHoleMaxY = std::clamp(holeMaxY, outerMinY, outerMaxY);
		const bool hasHole = clampedHoleMaxX > clampedHoleMinX && clampedHoleMaxY > clampedHoleMinY;
		if (!hasHole)
			return dispatchBand(outerMinX, outerMinY, outerMaxX - outerMinX, outerMaxY - outerMinY);

		const uint32_t outerWidth = outerMaxX - outerMinX;
		const uint32_t middleHeight = clampedHoleMaxY - clampedHoleMinY;
		return dispatchBand(outerMinX, outerMinY, outerWidth, clampedHoleMinY - outerMinY) &&
		       dispatchBand(outerMinX, clampedHoleMaxY, outerWidth, outerMaxY - clampedHoleMaxY) &&
		       dispatchBand(outerMinX, clampedHoleMinY, clampedHoleMinX - outerMinX, middleHeight) &&
		       dispatchBand(clampedHoleMaxX, clampedHoleMinY, outerMaxX - clampedHoleMaxX, middleHeight);
	};

	auto failAfterUnbind = [&]() {
		unbindPeripheryBindings();
		return FidelityFX::UpscaleResult::Failed;
	};

	const auto& preparedRect = foveatedRectCache.Rect(eyeIndex);
	const bool skipPeripheryUnderlay =
		!params.usePeripheryTAA && !params.visualizeMask && params.centerAlreadyPrepared &&
		IsNeuralRenderingRequested() && GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution &&
		!NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov) && neuralResult && neuralResult->dlssEvaluated &&
		eyePlan.output.CoversExtent(params.outputWidthPerEye, params.outputHeight) &&
		preparedRect.outputOffsetX == 0u && preparedRect.outputOffsetY == 0u &&
		preparedRect.outputWidth == params.outputWidthPerEye && preparedRect.outputHeight == params.outputHeight &&
		centerOutput && centerOutput->srv &&
		centerOutput->desc.Width == params.outputWidthPerEye && centerOutput->desc.Height == params.outputHeight;

	if (params.usePeripheryTAA) {
		if (hasTaaOuterRegion) {
			uint32_t tileCount = 0;
			const bool tileListBuilt = BuildPeripheryTAATileList(eyeIndex, params.outputWidthPerEye, params.outputHeight, params.centerScale, taaOuterScale, params.centerHorizontalScale, centerOffset.x, centerOffset.y, FoveatedRegionPlan::kDefaultPeripheryHistoryPadding, tileCount, params.discardExterior, params.exteriorSupportPadding);
			auto* tileList = peripheryHistory.Tiles(eyeIndex);
			if (tileListBuilt && tileCount > 0 && tileList) {
				if (!dispatchPeripheryTAA(tileList, tileCount, 0, 0, params.outputWidthPerEye, params.outputHeight))
					return FidelityFX::UpscaleResult::Failed;
			} else {
				if (state->frameAnnotations)
					state->BeginPerfEvent("Periphery TAA Fallback Rect");
				const bool fallbackDispatched = hasCenterUnderlayHole ?
				                                    dispatchRectMinusHole(
														taaDispatch.minX,
														taaDispatch.minY,
														taaDispatch.maxX,
														taaDispatch.maxY,
														underlayHole.minX,
														underlayHole.minY,
														underlayHole.maxX,
														underlayHole.maxY,
														dispatchPeripheryTAABand) :
				                                    dispatchPeripheryTAABand(taaDispatch.minX, taaDispatch.minY, taaDispatch.Width(), taaDispatch.Height());
				if (state->frameAnnotations)
					state->EndPerfEvent();
				if (!fallbackDispatched)
					return failAfterUnbind();
			}

			if (params.visualizeMask) {
				if (!dispatchRectMinusHole(0, 0, params.outputWidthPerEye, params.outputHeight,
						taaOuter.minX, taaOuter.minY, taaOuter.maxX, taaOuter.maxY, dispatchPeripheryBand))
					return failAfterUnbind();
			} else if (!DispatchFoveatedExteriorBands(params, outputColorUAV, taaOuter, taaOuter)) {
				return failAfterUnbind();
			}
		} else if (!dispatchPeripheryBand(0, 0, params.outputWidthPerEye, params.outputHeight)) {
			return failAfterUnbind();
		}
	} else if (!skipPeripheryUnderlay) {
		// The centre blend overwrites this conservative interior before publishing either eye.
		const bool omitCenterUnderlay =
			!params.visualizeMask && preparedCenter && hasCenterUnderlayHole &&
			!UsesFullImageFoveatedBlend() &&
			GetNeuralRenderingInsertionPoint() != NeuralRendering::InsertionPoint::FinalLdrPreUi &&
			GetLatchedNeuralRenderingInsertionPoint() != NeuralRendering::InsertionPoint::FinalLdrPreUi &&
			preparedCenter->desc.Width == centerRect.outputWidth && preparedCenter->desc.Height == centerRect.outputHeight &&
			underlayHole.minX >= eyePlan.output.minX && underlayHole.minY >= eyePlan.output.minY &&
			underlayHole.maxX <= eyePlan.output.maxX && underlayHole.maxY <= eyePlan.output.maxY;
		const bool dispatched = omitCenterUnderlay ?
		                            DispatchFoveatedExteriorBands(params, outputColorUAV, underlayHole, eyePlan.output) :
		                            dispatchPeripheryBand(0, 0, params.outputWidthPerEye, params.outputHeight);
		if (!dispatched)
			return failAfterUnbind();
	}

	unbindPeripheryBindings();

	if (params.visualizeMask)
		return FidelityFX::UpscaleResult::Ready;
	if (params.centerAlreadyPrepared) {
		const auto& rect = foveatedRectCache.Rect(eyeIndex);
		ID3D11ShaderResourceView* centerSRV = preparedCenter->srv.get();
		CharacterCompositeInputs characterComposite{};
		if (isolateCharacterOutput) {
			bool compositeInputsReady = false;
			if (useSubmitNeuralFloatOutput) {
				compositeInputsReady = ResolveSubmitCharacterCompositeInputs(
					eyeIndex, frame, params.neuralSourceFrame,
					params.neuralGeneration, rect.outputWidth, rect.outputHeight,
					centerSRV, characterComposite);
			} else {
				compositeInputsReady = ResolveCharacterCompositeInputs(
					eyeIndex, params.dlssViewportRole, frame,
					params.neuralSourceFrame, params.neuralGeneration,
					rect.outputWidth, rect.outputHeight,
					centerSRV, characterComposite);
			}
			if (!compositeInputsReady) {
				static bool loggedCharacterCompositeFallback = false;
				LogWarnOnceFmt(
					loggedCharacterCompositeFallback,
					"[DLSSNR][Character] Eye {} visual-isolation resources were lost; preserving normal DLSS",
					eyeIndex);
				neuralResult->applied = false;
				RequestHistoryReset();
				return FidelityFX::UpscaleResult::Failed;
			}
			centerSRV = characterComposite.center;
		}

		const float centerBlendFeather = std::isfinite(params.centerBlendFeather) ?
		                                     ClampFoveatedBlendFeather(params.centerBlendFeather) :
		                                     FoveatedCommon::kCenterFeather;
		RecordNeuralPassTelemetry(routeRole, eyeIndex, NeuralPhysicalPass::CenterBlend, true, false, frame);
		auto blendVisibleOutput =
			foveatedRectCache.Plan().eyes[eyeIndex].output;
		FoveatedRegionPlan::Rect partialNeuralOutput{};
		ID3D11ShaderResourceView* partialBaseline = nullptr;
		if (useSubmitNeuralFloatOutput && !isolateCharacterOutput) {
			const auto computeSubrect =
				NeuralRendering::BuildCenteredComputeSubrect(
					rect.outputWidth, rect.outputHeight,
					settings.neuralRenderingSingleSubrectScale);
			if (computeSubrect.Area() !=
				static_cast<std::uint64_t>(rect.outputWidth) * rect.outputHeight) {
				const auto neuralOutput = RestrictVisibleOutputToComputeSubrect(
					blendVisibleOutput, rect, computeSubrect);
				if (!neuralOutput.IsValid())
					return FidelityFX::UpscaleResult::Failed;
				if (!params.visualizeMask && !characterComposite.mask &&
					!characterComposite.baseline && !characterComposite.providerBlending &&
					FoveatedBlendPolicy::CanFusePartialNeural(UsesFullImageFoveatedBlend(), centerBlendFeather)) {
					partialNeuralOutput = neuralOutput;
					partialBaseline = centerOutput->srv.get();
				} else {
					if (!DispatchFoveatedBlendPass(
							centerOutput->srv.get(), outputColorUAV,
							params.outputWidthPerEye, params.outputHeight, rect,
							blendVisibleOutput, params.centerScale,
							params.centerHorizontalScale, centerOffset,
							centerBlendFeather)) {
						return FidelityFX::UpscaleResult::Failed;
					}
					blendVisibleOutput = neuralOutput;
				}
			}
		}
		const bool blended = dispatchPreparedComposite([&]() {
			return DispatchFoveatedBlendPass(
				centerSRV,
				outputColorUAV,
				params.outputWidthPerEye,
				params.outputHeight,
				rect,
				blendVisibleOutput,
				params.centerScale,
				params.centerHorizontalScale,
				centerOffset,
				centerBlendFeather,
				0,
				partialBaseline ? partialBaseline : characterComposite.baseline,
				characterComposite.mask.Get(), 0u, false,
				characterComposite.mask ? &characterComposite.maskSupport : nullptr, characterComposite.providerBlending,
				partialBaseline ? &partialNeuralOutput : nullptr);
		},
			static_cast<uint64_t>(blendVisibleOutput.Width()) * blendVisibleOutput.Height());
		return blended ? FidelityFX::UpscaleResult::Ready : FidelityFX::UpscaleResult::Failed;
	}

	return DispatchSingleFoveatedVendorEye(
		a_upscaleMethod,
		eyeIndex,
		params.centerColorInput,
		params.centerDepthInput,
		params.centerMotionVectorsInput,
		params.centerReactiveMaskInput,
		params.centerTransparencyMaskInput,
		params.outputWidthPerEye,
		params.outputHeight,
		params.inputWidthPerEye,
		params.inputHeight,
		params.centerScale,
		params.centerHorizontalScale,
		centerOffset,
		params.centerBlendFeather,
		params.centerColorInputBaseOffsetX,
		params.centerDepthInputBaseOffsetX,
		params.centerAuxInputBaseOffsetX,
		outputColorUAV,
		params.dlssViewportRole,
		params.submitSourceSubresource,
		params.submitSourceBoxValid ? &params.submitSourceBox : nullptr,
		true,
		NeuralCenterPhase::Disabled,
		false,
		neuralResult,
		false,
		false,
		nullptr,
		params.neuralSourceFrame,
		params.neuralGeneration);
}

FidelityFX::UpscaleResult Upscaling::DispatchFoveatedVendorUpscaling(UpscaleMethod a_upscaleMethod, ID3D11Resource* colorTexture, ID3D11Resource* depthTexture, ID3D11Resource* motionVectors, ID3D11Resource* reactiveMask, ID3D11Resource* transparencyMask, ID3D11Resource* colorOutput,
	const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions)
{
	if (!globals::game::isVR)
		return FidelityFX::UpscaleResult::Failed;
	if (!SupportsFoveatedVendorDispatch(a_upscaleMethod))
		return FidelityFX::UpscaleResult::Failed;

	if (!colorTexture || !depthTexture || !motionVectors || !reactiveMask || !transparencyMask)
		return FidelityFX::UpscaleResult::Failed;

	auto state = globals::state;
	if (!state)
		return FidelityFX::UpscaleResult::Failed;
	const bool neuralRequested = IsNeuralRenderingRequested();
	const auto neuralInsertionPoint = neuralRequested ?
	                                      GetLatchedNeuralRenderingInsertionPoint() :
	                                      NeuralRendering::kDefaultInsertionPoint;
	if (neuralRequested) {
		if (mainFinalLdrNeuralState.frame != state->frameCount)
			mainFinalLdrNeuralState = {};
		BeginNeuralCaptureFrame(NeuralStereoRouteRole::Main, state->frameCount);
	}
	const bool neuralHardMenuBlocked = neuralRequested &&
	                                   IsNeuralRenderingHardMenuBlocked(*this, state);
	const auto neuralTemporalAdmission = neuralRequested ? BuildNeuralTemporalAdmission(
															   NeuralStereoRouteRole::Main,
															   neuralHardMenuBlocked,
															   !neuralHardMenuBlocked) :
	                                                       NeuralRendering::TemporalAdmissionResult{};
	const uint32_t neuralSourceFrame =
		NeuralRendering::GetTemporalSourceFrame(neuralTemporalAdmission);
	if (neuralRequested)
		ObserveNeuralTemporalAdmission(NeuralStereoRouteRole::Main, neuralTemporalAdmission);

	uint32_t inputWidthPerEye = 0;
	uint32_t inputHeight = 0;
	uint32_t outputWidthPerEye = 0;
	uint32_t outputHeight = 0;
	if (!GetRuntimeFoveatedRegionDimensions(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight))
		return FidelityFX::UpscaleResult::Failed;

	const bool visualizeMask = false;
	const bool usePeripheryTAA = IsPeripheryTAAEnabled(a_upscaleMethod);
	const bool usePeripheryTAAProfile = usePeripheryTAA;
	const auto foveatedProfile = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
	const float centerScale = foveatedProfile.centerScale;
	const float centerHorizontalScale = foveatedProfile.centerHorizontalScale;
	const float effectiveCenterBlendFeather = GetNormalFoveatedBlendFeather(
		settings, usePeripheryTAA);
	if (!BuildFoveatedDispatchRects(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight, true, centerScale, effectiveCenterBlendFeather, centerHorizontalScale, a_upscaleMethod, usePeripheryTAAProfile))
		return FidelityFX::UpscaleResult::Failed;

	D3D11_UNORDERED_ACCESS_VIEW_DESC compositeView{};
	if (usePeripheryTAA && vrIntermediateColorOut[0] && vrIntermediateColorOut[0]->uav)
		vrIntermediateColorOut[0]->uav->GetDesc(&compositeView);
	if (!EnsureFoveatedDispatchShaders(usePeripheryTAA, visualizeMask, "", "skipping foveated vendor dispatch", compositeView.Format))
		return FidelityFX::UpscaleResult::Failed;

	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	auto renderer = globals::game::renderer;
	if (!context || !deferred || !deferred->linearSampler || !renderer)
		return FidelityFX::UpscaleResult::Failed;

	// Keep all foveated VR paths on per-eye inputs. The old DLAA/direct-source
	// shortcut, and the Peripheral TAA center pass, sampled kMAIN directly and
	// bypassed the HMD hidden-area cleanup from PreparePerEyeInputs.
	// Keep copyAuxiliaryInputs=false here: Encode Upscaling Textures has already
	// written the per-eye motion/reactive/transparency resources used by
	// Periphery TAA, and this pass must not overwrite them.
	const bool copyDepthInput = !visualizeMask && a_upscaleMethod == UpscaleMethod::kDLSS;
	if (!PreparePerEyeInputs(colorTexture, depthTexture, motionVectors, reactiveMask, transparencyMask, false, copyDepthInput, sourceDescriptions))
		return FidelityFX::UpscaleResult::Failed;
	if (usePeripheryTAA && !EnsurePeripheryTAAResources(outputWidthPerEye, outputHeight, colorTexture,
							   sourceDescriptions ? &sourceDescriptions->color : nullptr))
		return FidelityFX::UpscaleResult::Failed;

	const auto peripheryHistoryKey = usePeripheryTAA ?
	                                     GetPeripheryTAAHistoryKey(a_upscaleMethod, inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight) :
	                                     VRSubmitTemporalSnapshot::Key{};
	const bool resetPeripheryTAA = usePeripheryTAA && (ShouldResetHistoryThisFrame() || !peripheryHistory.CanReuse(peripheryHistoryKey));
	const uint32_t peripheryTAAReadIndex = peripheryHistory.ReadIndex();
	const uint32_t peripheryTAAWriteIndex = 1u - peripheryTAAReadIndex;
	const bool neuralDirectCommit =
		settings.neuralRenderingDirectCommit &&
		!UsesCharacterVisualIsolation(settings) &&
		!NeuralRendering::RunsBeforeDlss(GetNeuralRenderingArrangement());
	std::array<FoveatedEyeDispatchParams, 2> eyeParams{};

	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!vrIntermediateColorIn[eye] || !vrIntermediateColorIn[eye]->srv || !vrIntermediateColorIn[eye]->resource ||
			!vrIntermediateColorOut[eye] || !vrIntermediateColorOut[eye]->uav || !vrIntermediateColorOut[eye]->resource) {
			return FidelityFX::UpscaleResult::Failed;
		}

		ID3D11Resource* centerDepthInput = nullptr;
		if (!visualizeMask) {
			centerDepthInput = a_upscaleMethod == UpscaleMethod::kFSR ?
			                       (vrIntermediateLinearDepth[eye] ? vrIntermediateLinearDepth[eye]->resource.get() : nullptr) :
			                       (vrIntermediateDepth[eye] ? vrIntermediateDepth[eye]->resource.get() : nullptr);
			if (!centerDepthInput)
				return FidelityFX::UpscaleResult::Failed;
		}

		auto& params = eyeParams[eye];
		params.inputWidthPerEye = inputWidthPerEye;
		params.inputHeight = inputHeight;
		params.outputWidthPerEye = outputWidthPerEye;
		params.outputHeight = outputHeight;
		params.centerScale = centerScale;
		params.centerHorizontalScale = centerHorizontalScale;
		params.centerBlendFeather = effectiveCenterBlendFeather;
		params.usePeripheryTAA = usePeripheryTAA;
		params.usePeripheryTAAProfile = usePeripheryTAAProfile;
		params.visualizeMask = visualizeMask;
		params.resetPeripheryTAA = resetPeripheryTAA;
		params.peripheryTAAHistoryReadIndex = peripheryTAAReadIndex;
		params.peripheryTAAHistoryWriteIndex = peripheryTAAWriteIndex;
		ConfigureFoveatedPeripherySourceRegion(params, vrIntermediateColorIn[eye], inputWidthPerEye, inputHeight);
		params.centerColorInput = vrIntermediateColorIn[eye]->resource.get();
		params.centerDepthInput = centerDepthInput;
		params.centerMotionVectorsInput = vrIntermediateMotionVectors[eye] ? vrIntermediateMotionVectors[eye]->resource.get() : nullptr;
		params.centerReactiveMaskInput = vrIntermediateReactiveMask[eye] ? vrIntermediateReactiveMask[eye]->resource.get() : nullptr;
		params.centerTransparencyMaskInput = vrIntermediateTransparencyMask[eye] ? vrIntermediateTransparencyMask[eye]->resource.get() : nullptr;
		params.neuralDirectCommit = neuralDirectCommit;
		params.neuralSourceFrame = neuralSourceFrame;
		params.neuralGeneration =
			std::max<uint64_t>(vrDLSSRuntimeResourceGeneration, 1u);
	}

	const bool frameGenerationActive =
		IsNeuralRenderingFrameGenerationBlocked();
	const bool neuralBaseEligible =
		neuralRequested &&
		a_upscaleMethod == UpscaleMethod::kDLSS &&
		neuralTemporalAdmission.admitted &&
		!visualizeMask &&
		!frameGenerationActive &&
		!IsNeuralRenderingInsertionTransitionBlocked();
	const bool neuralRouteClaimed =
		neuralBaseEligible &&
		TryClaimNeuralRenderingRoute(NeuralStereoRouteRole::Main);
	const bool neuralEligible = neuralBaseEligible && neuralRouteClaimed;
	const bool currentCenterInsertion =
		neuralInsertionPoint ==
		NeuralRendering::InsertionPoint::UpscaledCenter;
	const auto neuralColorBuffersHDR = neuralRequested ? GetDLSSColorResourceHDR(colorTexture) : std::optional<bool>{};
	NeuralStereoRouteSnapshot neuralRoute{
		.valid = true,
		.role = NeuralStereoRouteRole::Main,
		.frame = state->frameCount,
		.generation = std::max<uint64_t>(vrDLSSRuntimeResourceGeneration, 1u),
		.arrangement = static_cast<uint32_t>(GetNeuralRenderingArrangement()),
		.insertionPoint = static_cast<uint32_t>(neuralInsertionPoint),
		.requested = neuralRequested,
		.eligible = neuralEligible,
		.sourceBatchEligible = neuralEligible,
		.sourceSignatureProven = true,
		.colorBuffersHDRKnown = neuralColorBuffersHDR.has_value(),
		.colorBuffersHDR = neuralColorBuffersHDR.value_or(false),
		.hdrRequired = false,
		.frameGenerationActive = frameGenerationActive,
		.frameGenerationGatePassed = !frameGenerationActive,
		.hardMenuBlocked = neuralHardMenuBlocked,
		.lateMenuCompositeReady = false,
		.csOverlayOpen = IsCommunityShadersMenuOpen(),
		.menuContinuityAllowed = !neuralHardMenuBlocked,
		.temporalAdmission = neuralTemporalAdmission,
	};
	if (!neuralRequested) {
		neuralRoute.disposition = NeuralStereoPairDisposition::NotRequested;
		neuralRoute.fallbackReason = NeuralStereoFallbackReason::NeuralDisabled;
	} else if (a_upscaleMethod != UpscaleMethod::kDLSS) {
		neuralRoute.disposition = NeuralStereoPairDisposition::NotRequested;
		neuralRoute.fallbackReason = NeuralStereoFallbackReason::MethodIneligible;
	} else if (!neuralTemporalAdmission.admitted) {
		neuralRoute.disposition =
			neuralTemporalAdmission.blockReason ==
					NeuralRendering::TemporalAdmissionBlockReason::MenuContext ?
				NeuralStereoPairDisposition::NotRequested :
				NeuralStereoPairDisposition::NormalDLSSPair;
		neuralRoute.fallbackReason =
			GetNeuralTemporalFallbackReason(neuralTemporalAdmission);
	} else if (visualizeMask) {
		neuralRoute.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		neuralRoute.fallbackReason = NeuralStereoFallbackReason::MaskVisualization;
	} else if (frameGenerationActive) {
		neuralRoute.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		neuralRoute.fallbackReason = NeuralStereoFallbackReason::FrameGeneration;
	} else if (!neuralRouteClaimed) {
		neuralRoute.disposition = NeuralStereoPairDisposition::NormalDLSSPair;
		neuralRoute.fallbackReason = NeuralStereoFallbackReason::RouteIneligible;
	}

	bool neuralPairApplied = false;
	std::array<NeuralCenterDispatchResult, 2> neuralResults{};
	const auto publishNeuralRoute = [&](bool a_committed, bool a_dispatchSucceeded) noexcept {
		if (!neuralRequested)
			return;
		for (uint32_t eye = 0; eye < neuralResults.size(); ++eye) {
			const uint32_t eyeBit = 1u << eye;
			if (neuralResults[eye].prepared)
				neuralRoute.preparedEyeMask |= eyeBit;
			if (neuralResults[eye].attempted)
				neuralRoute.attemptedEyeMask |= eyeBit;
			if (neuralResults[eye].applied)
				neuralRoute.appliedEyeMask |= eyeBit;
			if (neuralResults[eye].dlssEvaluated)
				neuralRoute.dlssEyeMask |= eyeBit;
		}
		const uint32_t bypassedEyeMask =
			(neuralResults[0].bypassed ? 0b01u : 0u) |
			(neuralResults[1].bypassed ? 0b10u : 0u);
		neuralRoute.bypassedEyeMask = bypassedEyeMask;
		const bool pairActuallyApplied =
			neuralPairApplied && NeuralRendering::IsCompleteNeuralStereoResult(
									 neuralRoute.appliedEyeMask, bypassedEyeMask);
		const bool pairBypassed =
			bypassedEyeMask == 0b11u;
		neuralRoute.committedEyeMask =
			a_committed && pairActuallyApplied ? neuralRoute.appliedEyeMask : 0u;
		neuralRoute.pairComplete = a_committed;
		if (!a_dispatchSucceeded) {
			neuralRoute.disposition = NeuralStereoPairDisposition::FallbackRequired;
			neuralRoute.fallbackReason = NeuralStereoFallbackReason::StereoDispatchFailed;
		} else if (neuralEligible && currentCenterInsertion) {
			neuralRoute.disposition = pairActuallyApplied ?
			                              NeuralStereoPairDisposition::NeuralPair :
			                              NeuralStereoPairDisposition::NormalDLSSPair;
			neuralRoute.fallbackReason = pairActuallyApplied ?
			                                 NeuralStereoFallbackReason::None :
			                                 (pairBypassed ?
													 NeuralStereoFallbackReason::None :
													 NeuralStereoFallbackReason::NeuralEvaluationFailed);
		}
		PublishNeuralStereoRouteSnapshot(neuralRoute);
	};
	const bool prepareNeuralCenterPair = !visualizeMask && IsNeuralRenderingRequested() &&
	                                     !NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), a_upscaleMethod == UpscaleMethod::kFSR);
	const auto centerResult = !prepareNeuralCenterPair ? FidelityFX::UpscaleResult::Ready : DispatchFoveatedVendorCenterStereo(a_upscaleMethod, eyeParams, neuralEligible, neuralPairApplied, &neuralResults);
	if (centerResult != FidelityFX::UpscaleResult::Ready) {
		publishNeuralRoute(false, false);
		UnbindUpscalingResources();
		return centerResult;
	}
	if (!visualizeMask && a_upscaleMethod == UpscaleMethod::kDLSS &&
		IsNeuralRenderingRequested() && currentCenterInsertion) {
		static bool loggedMainNeuralStereoResult = false;
		if (!loggedMainNeuralStereoResult) {
			loggedMainNeuralStereoResult = true;
			const uint32_t attemptedMask =
				(neuralResults[0].attempted ? 1u : 0u) |
				(neuralResults[1].attempted ? 2u : 0u);
			logger::info(
				"[DLSSNR][Stereo] Main-stage two-eye transaction ready: arrangement={}, insertionPoint={}, neuralApplied={}, attemptedMask=0x{:X}",
				NeuralRendering::GetPipelineArrangementName(GetNeuralRenderingArrangement()),
				NeuralRendering::GetInsertionPointName(neuralInsertionPoint),
				neuralPairApplied,
				attemptedMask);
		}
	}
	for (auto& params : eyeParams)
		params.centerAlreadyPrepared = prepareNeuralCenterPair;

	bool anyEyeComposited = false;
	static bool loggedFoveatedDispatchFailure = false;
	for (uint32_t eye = 0; eye < eyeParams.size(); ++eye) {
		try {
			const auto dispatchResult = DispatchFoveatedVendorEyeComposite(
				a_upscaleMethod, eye, eyeParams[eye], &neuralResults[eye]);
			if (dispatchResult != FidelityFX::UpscaleResult::Ready) {
				publishNeuralRoute(false, false);
				UnbindUpscalingResources();
				if (anyEyeComposited)
					RequestHistoryReset();
				return dispatchResult;
			}
			anyEyeComposited = true;
		} catch (const std::exception& e) {
			publishNeuralRoute(false, false);
			UnbindUpscalingResources();
			if (anyEyeComposited)
				RequestHistoryReset();
			LogWarnOnce(
				loggedFoveatedDispatchFailure,
				"[Upscaling] Foveated dispatch threw; skipping foveated vendor dispatch",
				e);
			return FidelityFX::UpscaleResult::Failed;
		} catch (...) {
			publishNeuralRoute(false, false);
			UnbindUpscalingResources();
			if (anyEyeComposited)
				RequestHistoryReset();
			LogWarnOnce(
				loggedFoveatedDispatchFailure,
				"[Upscaling] Foveated dispatch threw; skipping foveated vendor dispatch");
			return FidelityFX::UpscaleResult::Failed;
		}
	}

	if (!FinalizePerEyeOutputs(colorOutput ? colorOutput : colorTexture, inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight,
			sourceDescriptions ? &sourceDescriptions->color : nullptr)) {
		publishNeuralRoute(false, false);
		RequestHistoryReset();
		return FidelityFX::UpscaleResult::Failed;
	}
	if (usePeripheryTAA)
		peripheryHistory.Commit(peripheryHistoryKey);

	if (prepareNeuralCenterPair && neuralEligible &&
		neuralInsertionPoint ==
			NeuralRendering::InsertionPoint::FinalLdrPreUi) {
		for (uint32_t eye = 0; eye < neuralResults.size(); ++eye) {
			if (neuralResults[eye].dlssEvaluated)
				neuralRoute.dlssEyeMask |= 1u << eye;
		}
		neuralRoute.pairComplete = neuralRoute.dlssEyeMask == 0b11u;
		mainFinalLdrNeuralState = {
			.ready = neuralRoute.pairComplete,
			.frame = state->frameCount,
			.sourceWorldFrame = neuralSourceFrame,
			.generation = neuralRoute.generation,
			.settingsKey = BuildNeuralRenderingSettingsKey(settings),
			.inputWidthPerEye = inputWidthPerEye,
			.inputHeight = inputHeight,
			.outputWidthPerEye = outputWidthPerEye,
			.outputHeight = outputHeight,
			.route = neuralRoute,
		};
		if (!mainFinalLdrNeuralState.ready) {
			neuralRoute.disposition =
				NeuralStereoPairDisposition::NormalDLSSPair;
			neuralRoute.fallbackReason =
				NeuralStereoFallbackReason::StereoPreflightFailed;
			publishNeuralRoute(false, true);
		}
	} else {
		publishNeuralRoute(true, true);
	}
	return FidelityFX::UpscaleResult::Ready;
}

FidelityFX::UpscaleResult Upscaling::DispatchSubmitStageFoveatedVendorEye(UpscaleMethod a_upscaleMethod, uint32_t eyeIndex, uint32_t inputWidthPerEye, uint32_t inputHeight, uint32_t outputWidthPerEye, uint32_t outputHeight, bool protectPostProcessInput, ID3D11Resource* outputResource, ID3D11UnorderedAccessView* outputUAV, UINT submitSourceSubresource, const D3D11_BOX* submitSourceBox, NeuralCenterPhase neuralCenterPhase, bool neuralEyeApplied, NeuralCenterDispatchResult* neuralResult, bool neuralDirectCommit, bool neuralDirectOutputMayNeedRestore, NeuralRendering::RendererApplyArgs* neuralBatchArgs, uint32_t neuralSourceFrame, uint64_t neuralGeneration)
{
	(void)protectPostProcessInput;
	if (!globals::game::isVR || eyeIndex >= 2)
		return FidelityFX::UpscaleResult::Failed;
	if (!SupportsFoveatedVendorDispatch(a_upscaleMethod))
		return FidelityFX::UpscaleResult::Failed;
	if (!inputWidthPerEye || !inputHeight || !outputWidthPerEye || !outputHeight)
		return FidelityFX::UpscaleResult::Failed;
	const auto inputStereoLayout = ResolveVRSideBySideStereoLayout(inputWidthPerEye, inputHeight);
	if (!inputStereoLayout.IsValid())
		return FidelityFX::UpscaleResult::Failed;

	auto state = globals::state;
	auto deferred = globals::deferred;
	auto renderer = globals::game::renderer;
	if (!state || !deferred || !deferred->linearSampler || !renderer)
		return FidelityFX::UpscaleResult::Failed;

	if (!vrIntermediateColorIn[eyeIndex] || !vrIntermediateColorIn[eyeIndex]->resource || !vrIntermediateColorIn[eyeIndex]->srv ||
		!vrIntermediateColorOut[eyeIndex] || !vrIntermediateColorOut[eyeIndex]->resource || !vrIntermediateColorOut[eyeIndex]->uav) {
		return FidelityFX::UpscaleResult::Failed;
	}
	if (!outputResource)
		outputResource = vrIntermediateColorOut[eyeIndex]->resource.get();
	if (!outputUAV)
		outputUAV = vrIntermediateColorOut[eyeIndex]->uav.get();
	if (!outputResource || !outputUAV)
		return FidelityFX::UpscaleResult::Failed;

	const bool visualizeMask = false;
	const bool usePeripheryTAA = IsPeripheryTAAEnabled(a_upscaleMethod);
	const bool usePeripheryTAAProfile = usePeripheryTAA;
	const auto foveatedProfile = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
	const float centerScale = foveatedProfile.centerScale;
	const float centerHorizontalScale = foveatedProfile.centerHorizontalScale;
	const float effectiveCenterBlendFeather = GetNormalFoveatedBlendFeather(
		settings, usePeripheryTAA);
	if (!BuildFoveatedDispatchRects(inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight, true, centerScale, effectiveCenterBlendFeather, centerHorizontalScale, a_upscaleMethod, usePeripheryTAAProfile))
		return FidelityFX::UpscaleResult::Failed;

	D3D11_UNORDERED_ACCESS_VIEW_DESC compositeView{};
	outputUAV->GetDesc(&compositeView);
	if (!EnsureFoveatedDispatchShaders(usePeripheryTAA, visualizeMask, "Submit-stage ", "falling back to full-eye dispatch", compositeView.Format)) {
		return FidelityFX::UpscaleResult::Failed;
	}

	if (!visualizeMask) {
		const bool centerUsesFSRDepth = a_upscaleMethod == UpscaleMethod::kFSR;
		if ((!centerUsesFSRDepth && (!vrIntermediateDepth[eyeIndex] || !vrIntermediateDepth[eyeIndex]->resource || !vrIntermediateDepth[eyeIndex]->srv)) ||
			!vrIntermediateMotionVectors[eyeIndex] || !vrIntermediateMotionVectors[eyeIndex]->resource ||
			!vrIntermediateReactiveMask[eyeIndex] || !vrIntermediateReactiveMask[eyeIndex]->resource ||
			!vrIntermediateTransparencyMask[eyeIndex] || !vrIntermediateTransparencyMask[eyeIndex]->resource) {
			return FidelityFX::UpscaleResult::Failed;
		}
		if (centerUsesFSRDepth &&
			(!vrIntermediateLinearDepth[eyeIndex] || !vrIntermediateLinearDepth[eyeIndex]->resource)) {
			return FidelityFX::UpscaleResult::Failed;
		}
	}

	if (usePeripheryTAA) {
		if (!BorrowPeripheryTAADepth(a_upscaleMethod, eyeIndex, inputWidthPerEye, inputHeight) ||
			!vrIntermediateMotionVectors[eyeIndex] || !vrIntermediateMotionVectors[eyeIndex]->srv ||
			!vrIntermediateReactiveMask[eyeIndex] || !vrIntermediateReactiveMask[eyeIndex]->srv ||
			!vrIntermediateTransparencyMask[eyeIndex] || !vrIntermediateTransparencyMask[eyeIndex]->srv) {
			return FidelityFX::UpscaleResult::Failed;
		}
		if (!EnsurePeripheryTAAResources(outputWidthPerEye, outputHeight, outputResource))
			return FidelityFX::UpscaleResult::Failed;
	}

	const auto peripheryHistoryKey = usePeripheryTAA ?
	                                     GetPeripheryTAAHistoryKey(a_upscaleMethod, inputWidthPerEye, inputHeight, outputWidthPerEye, outputHeight) :
	                                     VRSubmitTemporalSnapshot::Key{};
	const bool resetPeripheryTAA = usePeripheryTAA && (ShouldResetHistoryThisFrame() || !peripheryHistory.CanReuse(peripheryHistoryKey));
	const uint32_t peripheryTAAReadIndex = peripheryHistory.ReadIndex();
	const uint32_t peripheryTAAWriteIndex = 1u - peripheryTAAReadIndex;

	ID3D11Resource* centerDepthInput = nullptr;
	if (!visualizeMask) {
		centerDepthInput = a_upscaleMethod == UpscaleMethod::kFSR ?
		                       (vrIntermediateLinearDepth[eyeIndex] ? vrIntermediateLinearDepth[eyeIndex]->resource.get() : nullptr) :
		                       (vrIntermediateDepth[eyeIndex] ? vrIntermediateDepth[eyeIndex]->resource.get() : nullptr);
		if (!centerDepthInput)
			return FidelityFX::UpscaleResult::Failed;
	}

	FoveatedEyeDispatchParams params{};
	params.inputWidthPerEye = inputWidthPerEye;
	params.inputHeight = inputHeight;
	params.outputWidthPerEye = outputWidthPerEye;
	params.outputHeight = outputHeight;
	params.centerScale = centerScale;
	params.centerHorizontalScale = centerHorizontalScale;
	params.centerBlendFeather = effectiveCenterBlendFeather;
	params.usePeripheryTAA = usePeripheryTAA;
	params.usePeripheryTAAProfile = usePeripheryTAAProfile;
	params.visualizeMask = visualizeMask;
	params.discardExterior = CanDiscardFoveatedPresentationExterior();
	params.exteriorSupportPadding = FoveatedExterior::kOutputSupportPadding +
	                                (protectPostProcessInput ? FoveatedExterior::kSharpeningInputPadding : 0u);
	params.resetPeripheryTAA = resetPeripheryTAA;
	params.peripheryTAAHistoryReadIndex = peripheryTAAReadIndex;
	params.peripheryTAAHistoryWriteIndex = peripheryTAAWriteIndex;
	ConfigureFoveatedPeripherySourceRegion(params, vrIntermediateColorIn[eyeIndex], inputWidthPerEye, inputHeight);
	params.centerColorInput = vrIntermediateColorIn[eyeIndex]->resource.get();
	params.centerDepthInput = centerDepthInput;
	params.centerMotionVectorsInput = vrIntermediateMotionVectors[eyeIndex] ? vrIntermediateMotionVectors[eyeIndex]->resource.get() : nullptr;
	params.centerReactiveMaskInput = vrIntermediateReactiveMask[eyeIndex] ? vrIntermediateReactiveMask[eyeIndex]->resource.get() : nullptr;
	params.centerTransparencyMaskInput = vrIntermediateTransparencyMask[eyeIndex] ? vrIntermediateTransparencyMask[eyeIndex]->resource.get() : nullptr;
	params.outputUAV = outputUAV;
	params.dlssViewportRole = Streamline::DLSSViewportRole::SubmitStageFoveatedCenter;
	params.neuralDirectCommit = neuralDirectCommit;
	params.neuralSourceFrame = neuralSourceFrame;
	params.neuralGeneration = std::max<uint64_t>(neuralGeneration, 1u);
	params.submitSourceSubresource = submitSourceSubresource;
	if (submitSourceBox) {
		params.submitSourceBox = *submitSourceBox;
		params.submitSourceBoxValid = true;
	}
	if (neuralCenterPhase != NeuralCenterPhase::Disabled) {
		const auto& eyePlan = foveatedRectCache.Plan().eyes[eyeIndex];
		if (const auto result = DispatchSingleFoveatedVendorEye(
				a_upscaleMethod,
				eyeIndex,
				params.centerColorInput,
				params.centerDepthInput,
				params.centerMotionVectorsInput,
				params.centerReactiveMaskInput,
				params.centerTransparencyMaskInput,
				params.outputWidthPerEye,
				params.outputHeight,
				params.inputWidthPerEye,
				params.inputHeight,
				params.centerScale,
				params.centerHorizontalScale,
				eyePlan.centerOffset,
				params.centerBlendFeather,
				params.centerColorInputBaseOffsetX,
				params.centerDepthInputBaseOffsetX,
				params.centerAuxInputBaseOffsetX,
				outputUAV,
				params.dlssViewportRole,
				params.submitSourceSubresource,
				params.submitSourceBoxValid ? &params.submitSourceBox : nullptr,
				false,
				neuralCenterPhase,
				neuralEyeApplied,
				neuralResult,
				neuralDirectCommit,
				neuralDirectOutputMayNeedRestore,
				neuralBatchArgs,
				params.neuralSourceFrame,
				params.neuralGeneration);
			result != FidelityFX::UpscaleResult::Ready) {
			return result;
		}
		if (neuralCenterPhase == NeuralCenterPhase::Stage)
			return FidelityFX::UpscaleResult::Ready;
		params.centerAlreadyPrepared = true;
	}

	static bool loggedFoveatedDispatchFailure = false;
	try {
		const auto dispatchResult = DispatchFoveatedVendorEyeComposite(
			a_upscaleMethod, eyeIndex, params, neuralResult);
		if (dispatchResult != FidelityFX::UpscaleResult::Ready) {
			UnbindUpscalingResources();
			return dispatchResult;
		}
	} catch (const std::exception& e) {
		UnbindUpscalingResources();
		LogWarnOnce(
			loggedFoveatedDispatchFailure,
			"[Upscaling] Submit-stage foveated dispatch threw; falling back to full-eye dispatch",
			e);
		MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage foveated dispatch");
		return FidelityFX::UpscaleResult::Failed;
	} catch (...) {
		UnbindUpscalingResources();
		LogWarnOnce(
			loggedFoveatedDispatchFailure,
			"[Upscaling] Submit-stage foveated dispatch threw; falling back to full-eye dispatch");
		MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage foveated dispatch");
		return FidelityFX::UpscaleResult::Failed;
	}

	auto& depthTexture = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	// Filtered post-processing can sample hidden pixels; direct outputs are
	// cleared after menu composition at the final submission boundary.
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleGPUPerformanceCounter(
		protectPostProcessInput ?
			VRRenderScaleGPUPerformanceCounter::EarlyHAMProtectedInputs :
			VRRenderScaleGPUPerformanceCounter::EarlyHAMDirectOutputSkips);
#endif
	if (protectPostProcessInput && depthTexture.depthSRV) {
		ClearHMDMaskForEye(
			HMDMaskClearPhase::SubmitStageFoveatedOutput,
			eyeIndex,
			outputUAV,
			REX::W32::AsReal(depthTexture.depthSRV),
			inputWidthPerEye,
			inputHeight,
			outputWidthPerEye,
			outputHeight,
			inputStereoLayout.eyes[eyeIndex].minX,
			0u);
	}

	if (usePeripheryTAA)
		peripheryHistory.CompleteEye(eyeIndex, peripheryHistoryKey);

	return FidelityFX::UpscaleResult::Ready;
}
