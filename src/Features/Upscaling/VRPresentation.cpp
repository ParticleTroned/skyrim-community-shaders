#include "Deferred.h"
#include "Features/ScreenshotFeature.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/HMDMaskClear.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoadProbe.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/VRMenuPointerShader.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR.h"
#include "Features/VR/StabilizerIntegration.h"
#include "GpuPass.h"
#include "Menu.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <mutex>
#include <optional>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	// Keep this layout in lockstep with ClearHMDMaskCB in
	// ClearHMDMaskCS.hlsl.

	HMDMaskClearConstants MakeHMDMaskClearConstants(
		uint32_t a_depthOffsetX,
		uint32_t a_colorOffsetX,
		uint32_t a_depthOffsetY,
		uint32_t a_colorOffsetY,
		uint32_t a_depthWidth,
		uint32_t a_depthHeight,
		uint32_t a_colorWidth,
		uint32_t a_colorHeight) noexcept
	{
		return {
			a_depthOffsetX,
			a_colorOffsetX,
			a_depthOffsetY,
			a_colorOffsetY,
			a_depthWidth,
			a_depthHeight,
			a_colorWidth,
			a_colorHeight,
		};
	}
}

bool Upscaling::IsVRMenuDesktopEyePairCompatible(
	const Texture2D& a_sourceTexture,
	uint32_t a_eyeWidth,
	uint32_t a_eyeHeight,
	const eastl::unique_ptr<Texture2D> (&a_eyePair)[2]) const
{
	if (!a_sourceTexture.resource ||
		!a_eyeWidth ||
		!a_eyeHeight ||
		a_sourceTexture.desc.MipLevels != 1 ||
		a_sourceTexture.desc.ArraySize != 1 ||
		a_sourceTexture.desc.SampleDesc.Count != 1) {
		return false;
	}
	for (const auto& eye : a_eyePair) {
		if (!eye ||
			!eye->resource ||
			!eye->srv ||
			eye->desc.Width != a_eyeWidth ||
			eye->desc.Height != a_eyeHeight ||
			eye->desc.Format != a_sourceTexture.desc.Format) {
			return false;
		}
	}
	return true;
}

bool Upscaling::EnsureVRMenuDesktopEyePair(
	DXGI_FORMAT a_format,
	uint32_t a_eyeWidth,
	uint32_t a_eyeHeight)
{
	const auto pairCompatible = [&](const eastl::unique_ptr<Texture2D>(&a_eyePair)[2]) {
		if (!a_eyeWidth || !a_eyeHeight || a_format == DXGI_FORMAT_UNKNOWN)
			return false;
		return std::all_of(std::begin(a_eyePair), std::end(a_eyePair), [&](const auto& a_eye) {
			return a_eye &&
			       a_eye->resource &&
			       a_eye->srv &&
			       a_eye->desc.Width == a_eyeWidth &&
			       a_eye->desc.Height == a_eyeHeight &&
			       a_eye->desc.Format == a_format;
		});
	};
	if (pairCompatible(vrMenuDesktopEyePair) && pairCompatible(vrMenuDesktopRetainedEyePair)) {
		return true;
	}
	try {
		eastl::unique_ptr<Texture2D> replacementPair[2];
		eastl::unique_ptr<Texture2D> replacementRetainedPair[2];
		for (uint32_t eye = 0; eye < 2; ++eye) {
			replacementPair[eye] = CreateNamedTexture2D(
				a_eyeWidth,
				a_eyeHeight,
				a_format,
				true,
				false,
				false,
				eye == 0 ? "VRMenuDesktopPendingLeft" : "VRMenuDesktopPendingRight");
			replacementRetainedPair[eye] = CreateNamedTexture2D(
				a_eyeWidth,
				a_eyeHeight,
				a_format,
				true,
				false,
				false,
				eye == 0 ? "VRMenuDesktopRetainedLeft" : "VRMenuDesktopRetainedRight");
			if (!replacementPair[eye] ||
				!replacementPair[eye]->resource ||
				!replacementPair[eye]->srv ||
				!replacementRetainedPair[eye] ||
				!replacementRetainedPair[eye]->resource ||
				!replacementRetainedPair[eye]->srv) {
				ResetVRMenuDesktopEyePairState();
				return false;
			}
		}
		InvalidateVRRenderScaleStereoPresentationPacket(true);
		vrMenuDesktopEyePair[0] = std::move(replacementPair[0]);
		vrMenuDesktopEyePair[1] = std::move(replacementPair[1]);
		vrMenuDesktopRetainedEyePair[0] = std::move(replacementRetainedPair[0]);
		vrMenuDesktopRetainedEyePair[1] = std::move(replacementRetainedPair[1]);
		ResetVRMenuDesktopEyePairState();
	} catch (const std::exception& e) {
		static bool loggedDesktopPairFailure = false;
		LogWarnOnce(loggedDesktopPairFailure, "[VRMenuComposite] Desktop eye-pair allocation failed", e);
		(void)MarkSubmitStageDeviceLostIfNeeded(e, "VR menu desktop eye-pair allocation");
		ResetVRMenuDesktopEyePairState();
		return false;
	} catch (...) {
		static bool loggedDesktopPairFailure = false;
		LogWarnOnce(loggedDesktopPairFailure, "[VRMenuComposite] Desktop eye-pair allocation failed");
		(void)MarkSubmitStageDeviceLostIfDeviceRemoved("VR menu desktop eye-pair allocation");
		ResetVRMenuDesktopEyePairState();
		return false;
	}
	return true;
}

bool Upscaling::PublishVRMenuDesktopEye(uint32_t a_eyeIndex, const Texture2D& a_outputTexture, uint32_t a_frame)
{
	if (a_eyeIndex >= 2 || !globals::d3d::context || !vrMenuCommittedLayerValid)
		return false;
	if (!IsVRMenuDesktopEyePairCompatible(
			a_outputTexture,
			a_outputTexture.desc.Width,
			a_outputTexture.desc.Height,
			vrMenuDesktopEyePair)) {
		return false;
	}

	if (vrMenuDesktopPairFrame != a_frame ||
		vrMenuDesktopPairGeneration != vrMenuCommittedLayerGeneration) {
		vrMenuDesktopPairFrame = a_frame;
		vrMenuDesktopPairGeneration = vrMenuCommittedLayerGeneration;
		vrMenuDesktopPairPlanGeneration = GetActiveVRRenderScaleContractGeneration();
		vrMenuDesktopPairReadyMask = 0;
		vrMenuDesktopPairPendingPresent = false;
	}

	globals::d3d::context->CopyResource(
		vrMenuDesktopEyePair[a_eyeIndex]->resource.get(),
		a_outputTexture.resource.get());
	if (MarkSubmitStageDeviceLostIfDeviceRemoved("VR menu desktop eye publication"))
		return false;
	vrMenuDesktopPairReadyMask |= 1u << a_eyeIndex;
	vrMenuDesktopPairPendingPresent = vrMenuDesktopPairReadyMask == 0x3u;
	return true;
}

void Upscaling::PresentVRMenuDesktopMirror(IDXGISwapChain* a_swapChain)
{
	if (!globals::game::isVR || !a_swapChain || !globals::state)
		return;

	const uint32_t frame = globals::state->frameCount;
	if (!CanPresentVRMenuCommittedLayer(frame)) {
		return;
	}

	// Replay only owned menu work; untouched frames retain the game's mirror.
	// A failed owned transaction may retain the last complete layer.
	if (!vrMenuFrameTransaction.poisoned &&
		(!vrMenuFrameTransaction.sealed || vrMenuCommittedLayerFrame != frame)) {
		return;
	}

	winrt::com_ptr<ID3D11Texture2D> backBuffer;
	if (FAILED(a_swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), backBuffer.put_void())) || !backBuffer)
		return;
	D3D11_TEXTURE2D_DESC backBufferDesc{};
	backBuffer->GetDesc(&backBufferDesc);
	(void)BlitVRRenderScaleDesktopMirror(
		backBuffer.get(),
		backBufferDesc,
		vrMenuFinalCompositeLayerWidth / 2u,
		vrMenuFinalCompositeLayerHeight,
		nullptr,
		true);
}

bool Upscaling::BlitVRRenderScaleDesktopMirror(
	ID3D11Texture2D* a_targetTexture,
	const D3D11_TEXTURE2D_DESC& a_targetDesc,
	uint32_t a_eyeWidth,
	uint32_t a_eyeHeight,
	Texture2D* const* a_eyeSources,
	bool a_compositeCommittedMenuLayer)
{
	Texture2D* defaultEyeSources[2] = {
		vrIntermediateColorOut[0].get(),
		vrIntermediateColorOut[1].get()
	};
	Texture2D* const* eyeSources = a_eyeSources ? a_eyeSources : defaultEyeSources;
	Texture2D* compositeSource = a_compositeCommittedMenuLayer ?
	                                 vrMenuCommittedCompositeLayer.get() :
	                                 nullptr;
	if (!a_targetTexture || a_targetDesc.Width < 2 || a_targetDesc.Height == 0 || !a_eyeWidth || !a_eyeHeight ||
		a_targetDesc.ArraySize != 1 || a_targetDesc.SampleDesc.Count != 1) {
		return false;
	}
	if (a_compositeCommittedMenuLayer) {
		if (!compositeSource || !compositeSource->srv ||
			compositeSource->desc.Width < a_eyeWidth * 2u ||
			compositeSource->desc.Height < a_eyeHeight) {
			return false;
		}
	} else {
		if (!eyeSources[0] || !eyeSources[1] || !eyeSources[0]->srv || !eyeSources[1]->srv ||
			eyeSources[0]->desc.Width < a_eyeWidth || eyeSources[0]->desc.Height < a_eyeHeight ||
			eyeSources[1]->desc.Width < a_eyeWidth || eyeSources[1]->desc.Height < a_eyeHeight) {
			return false;
		}
	}
	if ((a_targetDesc.BindFlags & D3D11_BIND_RENDER_TARGET) == 0) {
		return false;
	}

	auto* context = globals::d3d::context;
	auto* device = globals::d3d::device;
	auto* deferred = globals::deferred;
	auto* blendState = a_compositeCommittedMenuLayer ? vrMenuCompositeBlendState.get() : upscaleBlendState.get();
	if (!context || !device || !deferred || !deferred->linearSampler || !upscaleRasterizerState || !blendState ||
		(a_compositeCommittedMenuLayer && !vrMenuLayerCompositeCB)) {
		return false;
	}
	const DXGI_FORMAT targetRTVFormat = GetRenderTargetViewFormat(a_targetDesc.Format);
	if (!SupportsRenderTargetView(device, targetRTVFormat)) {
		return false;
	}

	ID3D11PixelShader* pixelShader = nullptr;
	try {
		pixelShader = a_compositeCommittedMenuLayer ?
		                  GetVRMenuLayerCompositePS() :
		                  GetVRDesktopMirrorBlitPS();
	} catch (const std::exception& e) {
		static bool loggedShaderFailure = false;
		LogWarnOnce(loggedShaderFailure, "[Upscaling] Desktop presentation shader unavailable; leaving mirror unchanged", e);
		if (MarkSubmitStageDeviceLostIfNeeded(e, "desktop mirror fallback shader creation")) {
			return false;
		}
	} catch (...) {
		static bool loggedShaderFailure = false;
		LogWarnOnce(loggedShaderFailure, "[Upscaling] Desktop presentation shader unavailable; leaving mirror unchanged");
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("desktop mirror fallback shader creation")) {
			return false;
		}
	}
	if (!pixelShader) {
		return false;
	}

	if (vrDesktopMirrorBlitTarget != a_targetTexture || !vrDesktopMirrorBlitRTV) {
		vrDesktopMirrorBlitRTV = nullptr;
		vrDesktopMirrorBlitTarget = nullptr;

		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = targetRTVFormat;
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		rtvDesc.Texture2D.MipSlice = 0;
		try {
			DX::ThrowIfFailed(device->CreateRenderTargetView(a_targetTexture, &rtvDesc, vrDesktopMirrorBlitRTV.put()));
			vrDesktopMirrorBlitTarget = a_targetTexture;
		} catch (const std::exception& e) {
			static bool loggedRTVFailure = false;
			LogWarnOnce(loggedRTVFailure, "[Upscaling] Desktop mirror fallback RTV creation failed; leaving mirror unchanged", e);
			if (MarkSubmitStageDeviceLostIfNeeded(e, "desktop mirror fallback RTV creation")) {
				return false;
			}
		} catch (...) {
			static bool loggedRTVFailure = false;
			LogWarnOnce(loggedRTVFailure, "[Upscaling] Desktop mirror fallback RTV creation failed; leaving mirror unchanged");
			if (MarkSubmitStageDeviceLostIfDeviceRemoved("desktop mirror fallback RTV creation")) {
				return false;
			}
		}
	}
	if (!vrDesktopMirrorBlitRTV) {
		return false;
	}

	auto* pointerLayer = a_compositeCommittedMenuLayer && globals::state ?
	                         GetCurrentVRMenuPointerOverlay(globals::state->frameCount) :
	                         nullptr;
	if (pointerLayer)
		pixelShader = vrMenuShaders.Get().pointerComposite.get();
	VRMenuPointerOverlay::CompositeBinding pointerBinding(context, pointerLayer);

	ID3D11VertexShader* previousVS = nullptr;
	ID3D11PixelShader* previousPS = nullptr;
	ID3D11HullShader* previousHS = nullptr;
	ID3D11DomainShader* previousDS = nullptr;
	ID3D11GeometryShader* previousGS = nullptr;
	ID3D11ShaderResourceView* previousSRV = nullptr;
	ID3D11SamplerState* previousSampler = nullptr;
	ID3D11Buffer* previousPSCB0 = nullptr;
	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> previousRTVs{};
	ID3D11DepthStencilView* previousDSV = nullptr;
	ID3D11BlendState* previousBlendState = nullptr;
	FLOAT previousBlendFactor[4] = {};
	UINT previousSampleMask = 0;
	ID3D11DepthStencilState* previousDepthStencilState = nullptr;
	UINT previousStencilRef = 0;
	ID3D11RasterizerState* previousRasterizerState = nullptr;
	std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> previousViewports{};
	UINT previousViewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> previousScissors{};
	UINT previousScissorCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	D3D11_PRIMITIVE_TOPOLOGY previousTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11InputLayout* previousInputLayout = nullptr;

	context->VSGetShader(&previousVS, nullptr, nullptr);
	context->PSGetShader(&previousPS, nullptr, nullptr);
	context->HSGetShader(&previousHS, nullptr, nullptr);
	context->DSGetShader(&previousDS, nullptr, nullptr);
	context->GSGetShader(&previousGS, nullptr, nullptr);
	context->PSGetShaderResources(0, 1, &previousSRV);
	context->PSGetSamplers(0, 1, &previousSampler);
	context->PSGetConstantBuffers(0, 1, &previousPSCB0);
	context->OMGetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), &previousDSV);
	context->OMGetBlendState(&previousBlendState, previousBlendFactor, &previousSampleMask);
	context->OMGetDepthStencilState(&previousDepthStencilState, &previousStencilRef);
	context->RSGetState(&previousRasterizerState);
	context->RSGetViewports(&previousViewportCount, previousViewports.data());
	context->RSGetScissorRects(&previousScissorCount, previousScissors.data());
	context->IAGetPrimitiveTopology(&previousTopology);
	context->IAGetInputLayout(&previousInputLayout);

	auto restoreState = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		ID3D11SamplerState* nullSampler = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
		context->PSSetSamplers(0, 1, &nullSampler);

		context->VSSetShader(previousVS, nullptr, 0);
		context->PSSetShader(previousPS, nullptr, 0);
		context->HSSetShader(previousHS, nullptr, 0);
		context->DSSetShader(previousDS, nullptr, 0);
		context->GSSetShader(previousGS, nullptr, 0);
		context->OMSetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), previousDSV);
		context->PSSetShaderResources(0, 1, &previousSRV);
		context->PSSetSamplers(0, 1, &previousSampler);
		context->PSSetConstantBuffers(0, 1, &previousPSCB0);
		context->OMSetBlendState(previousBlendState, previousBlendFactor, previousSampleMask);
		context->OMSetDepthStencilState(previousDepthStencilState, previousStencilRef);
		context->RSSetState(previousRasterizerState);
		context->RSSetViewports(previousViewportCount, previousViewportCount ? previousViewports.data() : nullptr);
		context->RSSetScissorRects(previousScissorCount, previousScissorCount ? previousScissors.data() : nullptr);
		context->IASetPrimitiveTopology(previousTopology);
		context->IASetInputLayout(previousInputLayout);

		if (previousVS)
			previousVS->Release();
		if (previousPS)
			previousPS->Release();
		if (previousHS)
			previousHS->Release();
		if (previousDS)
			previousDS->Release();
		if (previousGS)
			previousGS->Release();
		if (previousSRV)
			previousSRV->Release();
		if (previousSampler)
			previousSampler->Release();
		if (previousPSCB0)
			previousPSCB0->Release();
		for (auto* rtv : previousRTVs) {
			if (rtv)
				rtv->Release();
		}
		if (previousDSV)
			previousDSV->Release();
		if (previousBlendState)
			previousBlendState->Release();
		if (previousDepthStencilState)
			previousDepthStencilState->Release();
		if (previousRasterizerState)
			previousRasterizerState->Release();
		if (previousInputLayout)
			previousInputLayout->Release();
	});

	try {
		auto* vertexShader = a_compositeCommittedMenuLayer ? vrMenuShaders.Get().vertex.get() : GetUpscaleVS();
		if (!vertexShader) {
			return false;
		}

		ID3D11RenderTargetView* targetRTV = vrDesktopMirrorBlitRTV.get();
		ID3D11SamplerState* sampler = deferred->linearSampler;
		const float blendFactor[4] = {};
		context->OMSetRenderTargets(1, &targetRTV, nullptr);
		context->OMSetBlendState(blendState, blendFactor, 0xFFFFFFFF);
		context->OMSetDepthStencilState(nullptr, 0);
		context->RSSetState(upscaleRasterizerState.get());
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(vertexShader, nullptr, 0);
		context->HSSetShader(nullptr, nullptr, 0);
		context->DSSetShader(nullptr, nullptr, 0);
		context->GSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		context->PSSetSamplers(0, 1, &sampler);
		if (a_compositeCommittedMenuLayer) {
			VRMenuLayerCompositeCB compositeData{};
			compositeData.sourceScale = { 0.5f, 1.0f };
			compositeData.sourceOffset = { 0.0f, 0.0f };
			vrMenuLayerCompositeCB->Update(compositeData);
			auto* compositeBuffer = vrMenuLayerCompositeCB->CB();
			if (!compositeBuffer)
				return false;
			context->PSSetConstantBuffers(0, 1, &compositeBuffer);
		}

		if (a_compositeCommittedMenuLayer) {
			D3D11_VIEWPORT viewport{};
			viewport.TopLeftX = 0.0f;
			viewport.TopLeftY = 0.0f;
			viewport.Width = static_cast<float>(a_targetDesc.Width);
			viewport.Height = static_cast<float>(a_targetDesc.Height);
			viewport.MinDepth = 0.0f;
			viewport.MaxDepth = 1.0f;

			ID3D11ShaderResourceView* sourceSRV = compositeSource->srv.get();
			context->RSSetViewports(1, &viewport);
			context->PSSetShaderResources(0, 1, &sourceSRV);
			context->Draw(3, 0);
		} else {
			const uint32_t leftWidth = a_targetDesc.Width / 2u;
			const uint32_t rightWidth = a_targetDesc.Width - leftWidth;
			for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
				const uint32_t targetWidth = eyeIndex == 0 ? leftWidth : rightWidth;
				if (targetWidth == 0) {
					continue;
				}

				D3D11_VIEWPORT viewport{};
				viewport.TopLeftX = static_cast<float>(eyeIndex == 0 ? 0u : leftWidth);
				viewport.TopLeftY = 0.0f;
				viewport.Width = static_cast<float>(targetWidth);
				viewport.Height = static_cast<float>(a_targetDesc.Height);
				viewport.MinDepth = 0.0f;
				viewport.MaxDepth = 1.0f;

				ID3D11ShaderResourceView* sourceSRV = eyeSources[eyeIndex]->srv.get();
				context->RSSetViewports(1, &viewport);
				context->PSSetShaderResources(0, 1, &sourceSRV);
				context->Draw(3, 0);
			}
		}
		ID3D11ShaderResourceView* nullSRV = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
	} catch (const std::exception& e) {
		static bool loggedBlitFailure = false;
		LogWarnOnce(loggedBlitFailure, "[Upscaling] Desktop mirror fallback blit failed; leaving mirror unchanged", e);
		if (MarkSubmitStageDeviceLostIfNeeded(e, "desktop mirror fallback blit")) {
			return false;
		}
		return false;
	} catch (...) {
		static bool loggedBlitFailure = false;
		LogWarnOnce(loggedBlitFailure, "[Upscaling] Desktop mirror fallback blit failed; leaving mirror unchanged");
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("desktop mirror fallback blit")) {
			return false;
		}
		return false;
	}

	if (MarkSubmitStageDeviceLostIfDeviceRemoved("desktop mirror fallback blit")) {
		return false;
	}

	return true;
}

void Upscaling::ClearVRDirectUpscaledEyeOutput(uint32_t eyeIndex, ID3D11UnorderedAccessView* colorUAV, ID3D11ShaderResourceView* depthSRV,
	uint32_t depthWidthPerEye, uint32_t depthHeight, uint32_t colorWidthPerEye, uint32_t colorHeight, uint32_t colorOffsetX)
{
	if (!globals::game::isVR || eyeIndex >= 2 || !colorUAV || !depthSRV)
		return;
	if (!depthWidthPerEye || !depthHeight || !colorWidthPerEye || !colorHeight)
		return;

	ClearHMDMaskForEye(
		HMDMaskClearPhase::PerEyeOutput,
		eyeIndex,
		colorUAV,
		depthSRV,
		depthWidthPerEye,
		depthHeight,
		colorWidthPerEye,
		colorHeight,
		eyeIndex * depthWidthPerEye,
		colorOffsetX);
}

void Upscaling::ResetHMDMaskClearResources()
{
	vrClearHMDMaskCS.Reset();
	vrClearHMDMaskCB = nullptr;
}

bool Upscaling::EnsureHMDMaskClearResources()
{
	if (!globals::game::isVR)
		return false;

	auto* device = globals::d3d::device;
	if (!device)
		return false;
	if (ShouldReuseOrdinarySaveResources())
		return vrClearHMDMaskCS && vrClearHMDMaskCB;

	static bool loggedHMDMaskClearFailure = false;
	try {
		auto* shader = vrClearHMDMaskCS.Get(
			L"Data/Shaders/Upscaling/ClearHMDMaskCS.hlsl",
			{}, "cs_5_0", "main", "Upscaling::ClearHMDMaskCS");
		if (!shader) {
			MarkSubmitStageDeviceLostIfDeviceRemoved("HMD mask clear shader creation");
			return false;
		}

		if (!vrClearHMDMaskCB) {
			D3D11_BUFFER_DESC cbDesc{};
			cbDesc.ByteWidth = sizeof(HMDMaskClearConstants);
			cbDesc.Usage = D3D11_USAGE_DEFAULT;
			cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			DX::ThrowIfFailed(
				device->CreateBuffer(&cbDesc, nullptr, vrClearHMDMaskCB.put()));
			Util::SetResourceName(
				vrClearHMDMaskCB.get(), "Upscaling::HMDMaskClearConstants");
		}
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedHMDMaskClearFailure,
			"[Upscaling][HAM] Tiled exact HMD mask resources unavailable; hidden-area clear will be skipped",
			e);
		MarkSubmitStageDeviceLostIfNeeded(e, "HMD mask clear resource creation");
		ResetHMDMaskClearResources();
		return false;
	} catch (...) {
		LogWarnOnce(
			loggedHMDMaskClearFailure,
			"[Upscaling][HAM] Tiled exact HMD mask resources unavailable; hidden-area clear will be skipped");
		MarkSubmitStageDeviceLostIfDeviceRemoved("HMD mask clear resource creation");
		ResetHMDMaskClearResources();
		return false;
	}

	return vrClearHMDMaskCS && vrClearHMDMaskCB;
}

bool Upscaling::ShouldClearHMDMaskInPhase(Upscaling::HMDMaskClearPhase a_phase) const
{
	if (!globals::game::isVR)
		return false;
	if (ShouldDeferHMDClearMask() &&
		!((a_phase == HMDMaskClearPhase::SubmitStageInput || a_phase == HMDMaskClearPhase::SubmitStageOutput) &&
			CanContinueVRStartupSubmitMasks()))
		return false;

	// The normal VR vendor path and the render-scale submit path are mutually exclusive.
	// Keep HMD clears on the path that currently owns the eye outputs.
	bool submitStagePhase = false;
	switch (a_phase) {
	case HMDMaskClearPhase::PerEyeInput:
	case HMDMaskClearPhase::PerEyeOutput:
		break;
	case HMDMaskClearPhase::SubmitStageOutput:
	case HMDMaskClearPhase::SubmitStageFoveatedOutput:
	case HMDMaskClearPhase::SubmitStageInput:
		submitStagePhase = true;
		break;
	default:
		return false;
	}

	if (!IsVendorUpscalingMethod(GetRuntimeUpscaleMethod()))
		return false;

	const bool presentationUpscalingActive = IsPresentationUpscalingActive();
	if (!submitStagePhase)
		return !presentationUpscalingActive;

	return presentationUpscalingActive &&
	       runtimeResolutionPlan.owner == ResolutionOwner::VRRenderScaleMode;
}

bool Upscaling::DispatchHMDMaskClear(
	ID3D11UnorderedAccessView* colorUAV,
	ID3D11ShaderResourceView* depthSRV,
	uint32_t depthWidth,
	uint32_t depthHeight,
	uint32_t colorWidth,
	uint32_t colorHeight,
	uint32_t depthOffsetX,
	uint32_t colorOffsetX,
	uint32_t depthOffsetY,
	uint32_t colorOffsetY,
	bool a_verifyBindings,
	bool a_finalDispatch)
{
	const auto rejectDispatch = [&]() {
#ifdef DEVBENCH_BRIDGE_ENABLED
		vrHMDMaskRejectedDispatches.fetch_add(1, std::memory_order_relaxed);
#endif
		return false;
	};

	if (!globals::game::isVR ||
		!colorUAV || !depthSRV || !depthWidth || !depthHeight ||
		!colorWidth || !colorHeight) {
		return rejectDispatch();
	}

	// An 8x8 color group maps to at most eight depth texels only for equal-size
	// or upscaling output. Reject other mappings instead of changing predicates.
	if (depthWidth > colorWidth || depthHeight > colorHeight) {
		static bool loggedUnsupportedHMDMaskMapping = false;
		LogWarnOnce(
			loggedUnsupportedHMDMaskMapping,
			"[Upscaling][HAM] Tiled exact HMD mask clear rejected a downscaling mapping");
		return rejectDispatch();
	}

	auto* context = globals::d3d::context;
	if (!context || !EnsureHMDMaskClearResources() ||
		!vrClearHMDMaskCS || !vrClearHMDMaskCB) {
		return rejectDispatch();
	}

	const uint32_t dispatchX = (colorWidth + 7u) / 8u;
	const uint32_t dispatchY = (colorHeight + 7u) / 8u;

	context->CSSetShader(vrClearHMDMaskCS.get(), nullptr, 0);
	auto clearBindings = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		ID3D11UnorderedAccessView* nullUAV = nullptr;
		ID3D11Buffer* nullCB = nullptr;
		context->CSSetShaderResources(0, 1, &nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, &nullCB);
		context->CSSetShader(nullptr, nullptr, 0);
	});

	context->CSSetShaderResources(0, 1, &depthSRV);
	context->CSSetUnorderedAccessViews(0, 1, &colorUAV, nullptr);
	if (a_verifyBindings) {
		winrt::com_ptr<ID3D11ShaderResourceView> boundSRV;
		winrt::com_ptr<ID3D11UnorderedAccessView> boundUAV;
		context->CSGetShaderResources(0, 1, boundSRV.put());
		context->CSGetUnorderedAccessViews(0, 1, boundUAV.put());
		if (boundSRV.get() != depthSRV || boundUAV.get() != colorUAV)
			return rejectDispatch();
	}

	const auto clearMaskParams = MakeHMDMaskClearConstants(
		depthOffsetX,
		colorOffsetX,
		depthOffsetY,
		colorOffsetY,
		depthWidth,
		depthHeight,
		colorWidth,
		colorHeight);
	context->UpdateSubresource(
		vrClearHMDMaskCB.get(), 0, nullptr, &clearMaskParams, 0, 0);
	ID3D11Buffer* clearCB = vrClearHMDMaskCB.get();
	context->CSSetConstantBuffers(0, 1, &clearCB);

	{
		CS_GPU_PASS_SELECT(a_finalDispatch, "Upscaling::HAM::FinalTiledExact5x5", "Upscaling::HAM::InputTiledExact5x5");
		context->Dispatch(dispatchX, dispatchY, 1);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_finalDispatch) {
		vrHMDMaskFinalDispatches.fetch_add(1, std::memory_order_relaxed);
	} else {
		vrHMDMaskInputDispatches.fetch_add(1, std::memory_order_relaxed);
	}
#endif
	return true;
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::ResetVRHMDMaskDiagnostics()
{
	vrHMDMaskInputDispatches.store(0, std::memory_order_release);
	vrHMDMaskFinalDispatches.store(0, std::memory_order_release);
	vrHMDMaskRejectedDispatches.store(0, std::memory_order_release);
}

json Upscaling::BuildVRHMDMaskDiagnosticsStatus()
{
	return {
		{ "apiVersion", 5 },
		{ "implementation", "tiled_exact_5x5" },
		{ "configurable", false },
		{ "performance", {
							 { "tool", "communityshaders.profiler_api" },
							 { "timerPrefix", "Upscaling::HAM::" },
							 { "timers", json::array({ "Upscaling::HAM::InputTiledExact5x5",
											 "Upscaling::HAM::FinalTiledExact5x5" }) },
						 } },
		{ "robustness", {
							{ "inputDispatches", vrHMDMaskInputDispatches.load(std::memory_order_acquire) },
							{ "finalDispatches", vrHMDMaskFinalDispatches.load(std::memory_order_acquire) },
							{ "rejectedDispatches", vrHMDMaskRejectedDispatches.load(std::memory_order_acquire) },
						} },
		{ "safety", {
						{ "supportedMapping", "equal-size or upscaling output" },
						{ "unsupportedMapping", "reject and retain the original compositor path" },
					} },
	};
}
#endif

void Upscaling::RecordVRPostLoadHMDMaskRepair(
	Upscaling::HMDMaskClearPhase a_phase,
	uint32_t a_eyeIndex,
	ID3D11UnorderedAccessView* a_colorUAV,
	ID3D11ShaderResourceView* a_depthSRV,
	uint32_t a_depthWidth,
	uint32_t a_depthHeight,
	uint32_t a_colorWidth,
	uint32_t a_colorHeight,
	uint32_t a_depthOffsetX,
	uint32_t a_colorOffsetX,
	uint32_t a_depthOffsetY,
	uint32_t a_colorOffsetY,
	bool a_clearExecuted)
{
	if (!IsVRPostLoadCompositorHoldActive())
		return;

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	if (a_eyeIndex >= 2 || !globals::state)
		return;

	const auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	if (holdState != VRPostLoadCompositorHoldState::Holding &&
		holdState != VRPostLoadCompositorHoldState::ReleaseScheduled) {
		return;
	}

	VRPostLoadHMDMaskRepairEvidence* repairEvidence = nullptr;
	if (a_phase == HMDMaskClearPhase::PerEyeOutput) {
		repairEvidence = &vrPostLoadCompositorHoldFixedRepair;
	} else if (a_phase == HMDMaskClearPhase::SubmitStageOutput) {
		repairEvidence = &vrPostLoadCompositorHoldSubmitRepair;
	}
	if (!repairEvidence)
		return;

	const uint32_t currentFrame = std::max(globals::state->frameCount, 1u);
	const uint64_t currentState =
		repairEvidence->eyeMaskState.load(std::memory_order_acquire);
	const uint32_t currentMask =
		static_cast<uint32_t>(currentState >> 32) == currentFrame ?
			static_cast<uint32_t>(currentState) & 0x3u :
			0u;
	repairEvidence->eyeMaskState.store(
		(static_cast<uint64_t>(currentFrame) << 32) |
			(currentMask & ~(1u << a_eyeIndex)),
		std::memory_order_release);
	repairEvidence->textureIdentity[a_eyeIndex].store(0, std::memory_order_release);
	repairEvidence->method[a_eyeIndex].store(
		static_cast<uint32_t>(UpscaleMethod::kNONE),
		std::memory_order_release);
	repairEvidence->generation[a_eyeIndex].store(0, std::memory_order_release);

	if (!a_clearExecuted || !a_colorUAV || !a_depthSRV)
		return;
	std::optional<VRSubmitStageMaskRepairProof> submitStageRepairProof;
	if (a_phase == HMDMaskClearPhase::SubmitStageOutput) {
		submitStageRepairProof = ValidateVRSubmitStageMaskRepairContract(
			*this,
			globals::state,
			a_eyeIndex,
			a_colorUAV,
			a_depthSRV,
			a_depthWidth,
			a_depthHeight,
			a_colorWidth,
			a_colorHeight,
			a_depthOffsetX,
			a_colorOffsetX,
			a_depthOffsetY,
			a_colorOffsetY);
	}
	const bool exactMaskDeferralBypass =
		submitStageRepairProof &&
		submitStageRepairProof->mayBypassMaskDeferral;
	if (ShouldDeferHMDClearMask() &&
		!exactMaskDeferralBypass) {
		return;
	}
	if (postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		HasPendingVRUpscalingTransition() ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this)) {
		return;
	}

	winrt::com_ptr<ID3D11Resource> colorResource;
	winrt::com_ptr<ID3D11Resource> depthResource;
	a_colorUAV->GetResource(colorResource.put());
	a_depthSRV->GetResource(depthResource.put());
	if (!colorResource || !depthResource)
		return;

	auto repairMethod = GetRuntimeUpscaleMethod();
	auto repairIdentity = GetCOMIdentityAddress(colorResource.get());
	uint32_t generation = 0;
	bool exactRepair = false;
	if (a_phase == HMDMaskClearPhase::PerEyeOutput) {
		exactRepair = IsVRFixedVendorMaskRepairContractExact(
			*this,
			globals::state,
			a_eyeIndex,
			a_colorUAV,
			a_depthSRV,
			a_depthWidth,
			a_depthHeight,
			a_colorWidth,
			a_colorHeight,
			a_depthOffsetX,
			a_colorOffsetX,
			a_depthOffsetY,
			a_colorOffsetY,
			false);
	} else if (submitStageRepairProof) {
		repairMethod = submitStageRepairProof->method;
		generation = submitStageRepairProof->generation;
		exactRepair =
			repairIdentity == submitStageRepairProof->colorIdentity;
	}
	if (!exactRepair)
		return;

	repairEvidence->textureIdentity[a_eyeIndex].store(
		repairIdentity,
		std::memory_order_release);
	repairEvidence->method[a_eyeIndex].store(
		static_cast<uint32_t>(repairMethod),
		std::memory_order_release);
	repairEvidence->generation[a_eyeIndex].store(
		generation,
		std::memory_order_release);
	(void)RecordFrameEyeMaskState(
		repairEvidence->eyeMaskState,
		currentFrame,
		a_eyeIndex);
}

bool Upscaling::ClearHMDMaskForEye(Upscaling::HMDMaskClearPhase a_phase, uint32_t a_eyeIndex, ID3D11UnorderedAccessView* colorUAV, ID3D11ShaderResourceView* depthSRV,
	uint32_t depthWidth, uint32_t depthHeight, uint32_t colorWidth, uint32_t colorHeight, uint32_t depthOffsetX, uint32_t colorOffsetX, uint32_t depthOffsetY, uint32_t colorOffsetY, bool a_verifyBindings)
{
	if (a_eyeIndex >= 2)
		return false;

	const auto postLoadHoldState =
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	const bool postLoadRepairHoldActive =
		postLoadHoldState == VRPostLoadCompositorHoldState::Holding ||
		postLoadHoldState == VRPostLoadCompositorHoldState::ReleaseScheduled;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool maskRepairDeferred = ShouldDeferHMDClearMask();
#endif
	const bool validatedFixedVendorRepair =
		postLoadRepairHoldActive &&
		a_phase == HMDMaskClearPhase::PerEyeOutput &&
		IsVRFixedVendorMaskRepairContractExact(
			*this,
			globals::state,
			a_eyeIndex,
			colorUAV,
			depthSRV,
			depthWidth,
			depthHeight,
			colorWidth,
			colorHeight,
			depthOffsetX,
			colorOffsetX,
			depthOffsetY,
			colorOffsetY,
			true);
	std::optional<VRSubmitStageMaskRepairProof>
		submitStageRepairProof;
	if (postLoadRepairHoldActive &&
		a_phase == HMDMaskClearPhase::SubmitStageOutput) {
		submitStageRepairProof =
			ValidateVRSubmitStageMaskRepairContract(
				*this,
				globals::state,
				a_eyeIndex,
				colorUAV,
				depthSRV,
				depthWidth,
				depthHeight,
				colorWidth,
				colorHeight,
				depthOffsetX,
				colorOffsetX,
				depthOffsetY,
				colorOffsetY);
	}
	const bool validatedSubmitStageRepair =
		submitStageRepairProof.has_value();
	const bool ordinaryClear = ShouldClearHMDMaskInPhase(a_phase);
	const bool shouldClear =
		validatedFixedVendorRepair ||
		validatedSubmitStageRepair ||
		ordinaryClear;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool deferred =
		maskRepairDeferred &&
		!validatedFixedVendorRepair &&
		!(submitStageRepairProof &&
			submitStageRepairProof->mayBypassMaskDeferral);
	const auto recordObservation = [&](
									   bool a_executed,
									   uint64_t a_dispatchSequence = 0,
									   const VRLoadPresentationHAMCaptureToken* a_capture = nullptr) {
		if (!vrLoadPresentationProbeActive.load(std::memory_order_acquire))
			return;
		uintptr_t colorIdentity = 0;
		uintptr_t depthIdentity = 0;
		if (colorUAV) {
			winrt::com_ptr<ID3D11Resource> resource;
			colorUAV->GetResource(resource.put());
			colorIdentity = GetCOMIdentityAddress(resource.get());
		}
		if (depthSRV) {
			winrt::com_ptr<ID3D11Resource> resource;
			depthSRV->GetResource(resource.put());
			depthIdentity = GetCOMIdentityAddress(resource.get());
		}
		std::scoped_lock lock(vrLoadPresentationProbeObservationMutex);
		auto& observation =
			vrLoadPresentationHMDMaskObservations[a_eyeIndex]
												 [static_cast<uint32_t>(a_phase)];
		observation.sessionID =
			vrLoadPresentationProbeSessionID.load(std::memory_order_acquire);
		observation.compositorCycleToken =
			vrLoadPresentationHAMProbeSubmitContext.compositorCycleToken;
		observation.dispatchSequence = a_dispatchSequence;
		observation.captureSequence =
			a_capture && a_capture->requested ? a_capture->record.sequence : 0;
		observation.colorIdentity = colorIdentity;
		observation.depthIdentity = depthIdentity;
		observation.frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
		observation.eyeIndex = a_eyeIndex;
		observation.requestedEyeIndex =
			vrLoadPresentationHAMProbeSubmitContext.requestedEyeIndex;
		observation.phase = static_cast<uint32_t>(a_phase);
		observation.observed = true;
		observation.eligible = shouldClear;
		observation.deferred = deferred;
		observation.executed = a_executed;
		observation.captureRequested = a_capture && a_capture->requested;
		observation.captureStatus =
			observation.captureRequested ?
				a_capture->record.captureStatus :
				VRLoadPresentationProbeCaptureStatus::Pending;
	};
	if (postLoadHoldState == VRPostLoadCompositorHoldState::Holding &&
		a_phase == HMDMaskClearPhase::SubmitStageOutput) {
		WarmVRLoadPresentationHAMProbeResources(colorUAV);
	}
#endif
	if (!shouldClear) {
		RecordVRPostLoadHMDMaskRepair(
			a_phase,
			a_eyeIndex,
			colorUAV,
			depthSRV,
			depthWidth,
			depthHeight,
			colorWidth,
			colorHeight,
			depthOffsetX,
			colorOffsetX,
			depthOffsetY,
			colorOffsetY,
			false);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_phase == HMDMaskClearPhase::SubmitStageOutput) {
			RecordVRLoadPresentationHAMProbeTimeoutNoClear(
				vrLoadPresentationHAMProbeSubmitContext.compositorCycleToken,
				vrLoadPresentationHAMProbeSubmitContext.requestedEyeIndex,
				a_eyeIndex,
				shouldClear,
				deferred,
				static_cast<uint32_t>(a_phase));
		}
		recordObservation(false);
#endif
		return false;
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t probeDispatchSequence = 0;
	VRLoadPresentationHAMCaptureToken hamCapture{};
	std::optional<VRLoadPresentationHAMProbeHandoff> hamHandoff;
	if (vrLoadPresentationProbeActive.load(std::memory_order_acquire)) {
		probeDispatchSequence =
			vrLoadPresentationProbeHMDDispatchSequence.fetch_add(
				1,
				std::memory_order_relaxed) +
			1u;
		const bool requestedSubmitEye =
			vrLoadPresentationHAMProbeSubmitContext.requestedEyeIndex ==
			a_eyeIndex;
		const bool terminalSubmitHandoff =
			postLoadHoldState == VRPostLoadCompositorHoldState::ReleaseScheduled &&
			a_phase == HMDMaskClearPhase::SubmitStageOutput &&
			requestedSubmitEye;
		if (terminalSubmitHandoff) {
			const auto holdRoute = static_cast<VRPostLoadCompositorHoldRoute>(
				vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire));
			const auto route =
				holdRoute == VRPostLoadCompositorHoldRoute::MainMenuLoad ?
					VRLoadPresentationHAMProbeHandoffRoute::MainMenuLoad :
				holdRoute == VRPostLoadCompositorHoldRoute::InGameLoad ?
					VRLoadPresentationHAMProbeHandoffRoute::InGameLoad :
					VRLoadPresentationHAMProbeHandoffRoute::Unknown;
			const uint64_t holdStartTickMs =
				vrPostLoadCompositorHoldStartTickMs.load(std::memory_order_acquire);
			const uint64_t currentTickMs = ::GetTickCount64();
			hamHandoff = VRLoadPresentationHAMProbeHandoff{
				.source = VRLoadPresentationHAMProbeHandoffSource::StereoRelease,
				.route = route,
				.protectionEpoch = vrPostLoadCompositorHoldEpoch.load(
					std::memory_order_acquire),
				.loadingSerial = vrPostLoadCompositorHoldLoadingSerial.load(
					std::memory_order_acquire),
				.compositorCycleToken =
					vrLoadPresentationHAMProbeSubmitContext.compositorCycleToken,
				.holdElapsedMs =
					holdStartTickMs != 0 ? currentTickMs - holdStartTickMs : 0,
				.softDeadlineMs =
					GetVRPostLoadCompositorHoldSoftDeadlineMilliseconds(holdRoute),
				.hardDeadlineMs =
					GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(holdRoute),
			};
		} else if (a_phase == HMDMaskClearPhase::SubmitStageOutput) {
			hamHandoff = TryClaimVRLoadPresentationHAMProbeTimeoutClear(
				vrLoadPresentationHAMProbeSubmitContext.compositorCycleToken,
				vrLoadPresentationHAMProbeSubmitContext.requestedEyeIndex,
				a_eyeIndex);
		}
		if (hamHandoff) {
			hamCapture = BeginVRLoadPresentationHAMCapture(
				probeDispatchSequence,
				globals::state ? std::max(globals::state->frameCount, 1u) : 0u,
				a_eyeIndex,
				static_cast<uint32_t>(a_phase),
				*hamHandoff,
				colorUAV,
				depthSRV,
				depthWidth,
				depthHeight,
				colorWidth,
				colorHeight,
				depthOffsetX,
				colorOffsetX,
				depthOffsetY,
				colorOffsetY);
		}
	}
#endif

	const bool executed = DispatchHMDMaskClear(
		colorUAV,
		depthSRV,
		depthWidth,
		depthHeight,
		colorWidth,
		colorHeight,
		depthOffsetX,
		colorOffsetX,
		depthOffsetY,
		colorOffsetY,
		a_verifyBindings && (validatedFixedVendorRepair ||
								validatedSubmitStageRepair),
		true);

#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_phase == HMDMaskClearPhase::SubmitStageFoveatedOutput && executed) {
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::EarlyHAMClearExecutions);
	}
	CompleteVRLoadPresentationHAMCapture(hamCapture, executed, colorUAV);
	if (hamHandoff &&
		hamHandoff->source ==
			VRLoadPresentationHAMProbeHandoffSource::TimeoutRelease) {
		uintptr_t clearColorIdentity = hamCapture.record.colorIdentity;
		if (clearColorIdentity == 0 && colorUAV) {
			try {
				winrt::com_ptr<ID3D11Resource> resource;
				colorUAV->GetResource(resource.put());
				clearColorIdentity = GetCOMIdentityAddress(resource.get());
			} catch (...) {
				// Keep the failed identity explicit in the correlation result.
			}
		}
		CompleteVRLoadPresentationHAMProbeTimeoutClear(
			*hamHandoff,
			a_eyeIndex,
			clearColorIdentity,
			shouldClear,
			deferred,
			executed,
			static_cast<uint32_t>(a_phase),
			probeDispatchSequence,
			hamCapture);
	}
#endif

	RecordVRPostLoadHMDMaskRepair(
		a_phase,
		a_eyeIndex,
		colorUAV,
		depthSRV,
		depthWidth,
		depthHeight,
		colorWidth,
		colorHeight,
		depthOffsetX,
		colorOffsetX,
		depthOffsetY,
		colorOffsetY,
		executed);

#ifdef DEVBENCH_BRIDGE_ENABLED
	recordObservation(executed, probeDispatchSequence, &hamCapture);
#endif
	return executed;
}

bool Upscaling::UpdateVRSubmitDesktopMirror(uint32_t eyeIndex, uint32_t currentFrame, uint64_t a_compositorCycleToken,
	ID3D11Texture2D* sourceTexture, const D3D11_TEXTURE2D_DESC& sourceDesc, uint32_t eyeWidthOut, uint32_t eyeHeightOut)
{
	auto* context = globals::d3d::context;
	if (!context || !sourceTexture || eyeIndex >= 2 || !eyeWidthOut || !eyeHeightOut)
		return false;
	const bool mirrorRequested =
		globals::features::vr.settings.StabilizeRenderScaleDesktopMirror ||
		IsFoveatedMaskVisualizationEnabled(GetRuntimeUpscaleMethod()) ||
		globals::features::screenshotFeature.HasPendingDesktopMirrorCapture();
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleGPUPerformanceCounter(
		mirrorRequested ?
			VRRenderScaleGPUPerformanceCounter::MirrorConsumerRequests :
			VRRenderScaleGPUPerformanceCounter::MirrorConsumerSkips);
#endif
	if (!mirrorRequested) {
		vrDesktopMirrorBlitRTV = nullptr;
		vrDesktopMirrorBlitTarget = nullptr;
		submitStageMirrorEyeReady = {};
	} else {
		const bool canMirrorToSource =
			sourceDesc.ArraySize == 1 &&
			sourceDesc.Width >= eyeWidthOut * 2 &&
			sourceDesc.Height >= eyeHeightOut &&
			vrIntermediateColorOut[0] && vrIntermediateColorOut[1] &&
			vrIntermediateColorOut[0]->resource && vrIntermediateColorOut[1]->resource &&
			vrIntermediateColorOut[0]->desc.Width >= eyeWidthOut &&
			vrIntermediateColorOut[0]->desc.Height >= eyeHeightOut &&
			vrIntermediateColorOut[1]->desc.Width >= eyeWidthOut &&
			vrIntermediateColorOut[1]->desc.Height >= eyeHeightOut &&
			vrIntermediateColorOut[0]->desc.Format == sourceDesc.Format &&
			vrIntermediateColorOut[1]->desc.Format == sourceDesc.Format;
		const auto consumeReadyMirrorPair = [&]() {
			if (!VRSubmitTemporalSnapshot::MatchesProducer(submitStageMirrorFrame, submitStageMirrorCycle, currentFrame, a_compositorCycleToken) || submitStageMirrorSourceTexture != sourceTexture) {
				submitStageMirrorFrame = currentFrame;
				submitStageMirrorCycle = a_compositorCycleToken;
				submitStageMirrorSourceTexture = sourceTexture;
				submitStageMirrorEyeReady = {};
			}

			submitStageMirrorEyeReady[eyeIndex] = true;
			if (!submitStageMirrorEyeReady[0] || !submitStageMirrorEyeReady[1])
				return false;

			submitStageMirrorEyeReady = {};
			return true;
		};
		if (canMirrorToSource) {
			vrDesktopMirrorBlitRTV = nullptr;
			vrDesktopMirrorBlitTarget = nullptr;

			if (consumeReadyMirrorPair()) {
				D3D11_BOX mirrorBox{ 0, 0, 0, eyeWidthOut, eyeHeightOut, 1 };
				context->CopySubresourceRegion(sourceTexture, 0, 0, 0, 0, vrIntermediateColorOut[0]->resource.get(), 0, &mirrorBox);
				context->CopySubresourceRegion(sourceTexture, 0, eyeWidthOut, 0, 0, vrIntermediateColorOut[1]->resource.get(), 0, &mirrorBox);
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordVRRenderScaleGPUPerformanceCounter(
					VRRenderScaleGPUPerformanceCounter::MirrorCopyPairs);
#endif
				if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage mirror writeback"))
					return false;
			}
		} else {
			if (consumeReadyMirrorPair()) {
				// Preview may run before vendor recovery; keep its mirror allocation-free too.
				if ((ShouldReuseOrdinarySaveResources() || ShouldDeferVRVendorLifecycleMutation()) &&
					(vrDesktopMirrorBlitTarget != sourceTexture || !vrDesktopMirrorBlitRTV ||
						!vrDesktopMirrorBlitPS || !upscaleVS))
					return true;
				static bool loggedSubmitStageMirrorFallbackFailure = false;
				const bool mirrorUpdated = BlitVRRenderScaleDesktopMirror(sourceTexture, sourceDesc, eyeWidthOut, eyeHeightOut);
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (mirrorUpdated) {
					RecordVRRenderScaleGPUPerformanceCounter(
						VRRenderScaleGPUPerformanceCounter::MirrorBlitPairs);
				}
#endif
				if (!mirrorUpdated && IsSubmitStageDeviceLost())
					return false;
				if (!mirrorUpdated && !loggedSubmitStageMirrorFallbackFailure) {
					logger::warn(
						"[Upscaling] Desktop mirror fallback could not update incompatible render-scale submit texture. source={}x{} array={} format={} outputL={}x{} format={} outputR={}x{} format={}",
						sourceDesc.Width,
						sourceDesc.Height,
						sourceDesc.ArraySize,
						static_cast<uint32_t>(sourceDesc.Format),
						vrIntermediateColorOut[0] ? vrIntermediateColorOut[0]->desc.Width : 0,
						vrIntermediateColorOut[0] ? vrIntermediateColorOut[0]->desc.Height : 0,
						vrIntermediateColorOut[0] ? static_cast<uint32_t>(vrIntermediateColorOut[0]->desc.Format) : 0,
						vrIntermediateColorOut[1] ? vrIntermediateColorOut[1]->desc.Width : 0,
						vrIntermediateColorOut[1] ? vrIntermediateColorOut[1]->desc.Height : 0,
						vrIntermediateColorOut[1] ? static_cast<uint32_t>(vrIntermediateColorOut[1]->desc.Format) : 0);
					loggedSubmitStageMirrorFallbackFailure = true;
				}
			}
		}
	}

	return true;
}
