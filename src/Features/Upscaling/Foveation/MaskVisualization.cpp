#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/NeuralRendering/ComputeStateGuard.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "GpuPass.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <array>
#include <cstdint>
#include <exception>

using namespace UpscalingDetail;

void Upscaling::EndFoveatedMaskVisualization()
{
	pendingFoveatedMaskScaling.reset();
	if (!settings.foveatedPeripheryMaskVisualization)
		return;
	settings.foveatedPeripheryMaskVisualization = false;
	InvalidateFrameScopedUpscalingState();
	RequestHistoryReset();
}

bool Upscaling::IsFoveatedMaskVisualizationEnabled(UpscaleMethod a_upscaleMethod) const
{
	return globals::game::isVR && IsFoveatedVendorDispatchRequested(settings, a_upscaleMethod) &&
	       settings.foveatedPeripheryMaskVisualization && globals::state &&
	       !globals::state->pendingPostLoadRuntimeReset &&
	       !IsMainMenuContextActive() && !IsLoadingMenuContextActive() &&
	       !IsVRLoadingSubmitProtectionContextActive(*this, globals::state);
}

bool Upscaling::DispatchFoveatedMaskVisualization(uint32_t a_eyeIndex, uint32_t a_inputWidth, uint32_t a_inputHeight)
{
	auto* context = globals::d3d::context;
	if (!globals::game::isVR || a_eyeIndex >= std::size(vrIntermediateColorOut) ||
		!context || !settings.foveatedPeripheryMaskVisualization || IsSubmitStageDeviceLost())
		return false;
	const auto& input = vrIntermediateColorIn[a_eyeIndex];
	const auto& output = vrIntermediateColorOut[a_eyeIndex];
	if (!input || !input->resource || !input->srv || !a_inputWidth || !a_inputHeight ||
		a_inputWidth > input->desc.Width || a_inputHeight > input->desc.Height ||
		!output || !output->resource || !output->uav || !output->desc.Width || !output->desc.Height)
		return false;
	// A preview can reuse resources during a save or relatch, but cannot create them.
	if (ShouldDeferVRVendorLifecycleMutation() && (!foveatedPeripheryCS || !foveatedPeripheryCB))
		return false;
	if (!EnsureFoveatedDispatchShaders(false, true, "Mask preview ", "keeping normal presentation"))
		return false;

	CS_GPU_PASS("Upscaling::FoveatedMaskVisualization");
	NeuralRendering::ComputeStateGuard<1> previewState(context);
	winrt::com_ptr<ID3D11SamplerState> previousSampler;
	context->CSGetSamplers(0, 1, previousSampler.put());
	const auto restoreSampler = ScopeExit([&]() {
		auto* sampler = previousSampler.get();
		context->CSSetSamplers(0, 1, &sampler);
	});
	static bool loggedMaskPreviewFailure = false;
	try {
		const auto profile = GetFoveatedMaskProfileParams(settings, settings.periphery_taa_enable);
		const auto offset = GetResolvedFoveatedMaskCenterOffsets(settings.periphery_taa_enable)[a_eyeIndex];
		return DispatchFoveatedPeripheryPass(input->srv.get(), output->uav.get(), input->desc.Width, input->desc.Height,
				   output->desc.Width, output->desc.Height, 0, 0, output->desc.Width, output->desc.Height,
				   profile.centerScale, profile.centerHorizontalScale, false,
				   static_cast<float>(a_inputWidth) / input->desc.Width,
				   static_cast<float>(a_inputHeight) / input->desc.Height,
				   0.0f, 0.0f, offset.x, offset.y, true, a_eyeIndex) &&
		       !MarkSubmitStageDeviceLostIfDeviceRemoved("FOV mask visualization");
	} catch (const std::exception& e) {
		LogWarnOnce(loggedMaskPreviewFailure, "[Upscaling] FOV mask preview unavailable; keeping normal presentation", e);
		MarkSubmitStageDeviceLostIfNeeded(e, "FOV mask visualization");
	} catch (...) {
		LogWarnOnce(loggedMaskPreviewFailure, "[Upscaling] FOV mask preview unavailable; keeping normal presentation");
		MarkSubmitStageDeviceLostIfDeviceRemoved("FOV mask visualization");
	}
	return false;
}

bool Upscaling::TryDrawMainFoveatedMaskVisualization(bool a_allowResourceCreation)
{
	auto* renderer = globals::game::renderer;
	auto* context = globals::d3d::context;
	if (!renderer || !context)
		return false;
	uint32_t inputWidth = 0, inputHeight = 0, outputWidth = 0, outputHeight = 0;
	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	D3D11_TEXTURE2D_DESC mainDesc{};
	try {
		if (!GetRuntimeFoveatedRegionDimensions(inputWidth, inputHeight, outputWidth, outputHeight) ||
			!TryGetTexture2DDesc(REX::W32::AsReal(main.texture), mainDesc) ||
			mainDesc.Width < uint64_t(outputWidth) * 2u || mainDesc.Height < outputHeight ||
			!EnsureVRPresentationTextures(inputWidth, inputHeight, outputWidth, outputHeight, REX::W32::AsReal(main.texture),
				a_allowResourceCreation, mainDesc.Format))
			return false;
		NeuralRendering::ComputeStateGuard<1> previewState(context);
		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> previousTargets{};
		winrt::com_ptr<ID3D11DepthStencilView> previousDepth;
		context->OMGetRenderTargets(static_cast<UINT>(previousTargets.size()), previousTargets.data(), previousDepth.put());
		const auto restoreState = ScopeExit([&]() {
			context->OMSetRenderTargets(static_cast<UINT>(previousTargets.size()), previousTargets.data(), previousDepth.get());
			for (auto* target : previousTargets)
				if (target)
					target->Release();
		});
		context->OMSetRenderTargets(0, nullptr, nullptr);
		if (mainDesc.Width < uint64_t(inputWidth) * 2u || mainDesc.Height < inputHeight)
			return false;
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const auto& input = vrIntermediateColorIn[eye];
			if (!input || !input->resource || !input->srv ||
				input->desc.Width < inputWidth || input->desc.Height < inputHeight)
				return false;
			const D3D11_BOX sourceBox{ eye * inputWidth, 0, 0, (eye + 1u) * inputWidth, inputHeight, 1 };
			context->CopySubresourceRegion(input->resource.get(), 0, 0, 0, 0, REX::W32::AsReal(main.texture), 0, &sourceBox);
		}
		if (!DispatchFoveatedMaskVisualization(0, inputWidth, inputHeight) ||
			!DispatchFoveatedMaskVisualization(1, inputWidth, inputHeight))
			return false;
		return FinalizePerEyeOutputs(REX::W32::AsReal(main.texture), inputWidth, inputHeight, outputWidth, outputHeight);
	} catch (const std::exception& e) {
		static bool loggedMaskPreviewFailure = false;
		LogWarnOnce(loggedMaskPreviewFailure, "[Upscaling] FOV mask preview unavailable; continuing normal upscaling", e);
		MarkSubmitStageDeviceLostIfNeeded(e, "main-pass FOV mask preview");
	} catch (...) {
		static bool loggedMaskPreviewFailure = false;
		LogWarnOnce(loggedMaskPreviewFailure, "[Upscaling] FOV mask preview unavailable; continuing normal upscaling");
		MarkSubmitStageDeviceLostIfDeviceRemoved("main-pass FOV mask preview");
	}
	return false;
}
