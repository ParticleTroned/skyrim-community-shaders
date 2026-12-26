#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "GpuPass.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <array>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <format>
#include <limits>

using namespace UpscalingDetail;

bool Upscaling::EnsureFoveatedTexture(eastl::unique_ptr<Texture2D>& texture, ID3D11Resource* source, uint32_t width, uint32_t height, bool copyBindFlags, bool createSRV, bool createUAV, bool createRTV, const char* name, DXGI_FORMAT formatOverride,
	const UpscalingTextures::TextureSourceDescription* sourceDescription)
{
	if (!source || !width || !height)
		return false;

	UpscalingTextures::TextureSourceDescription localDescription;
	if (!sourceDescription || !sourceDescription->Matches(source)) {
		if (!localDescription.Capture(source))
			return false;
		sourceDescription = &localDescription;
	}
	const auto& sourceDesc = sourceDescription->Desc();
	const DXGI_FORMAT textureFormat = formatOverride != DXGI_FORMAT_UNKNOWN ?
	                                      formatOverride :
	                                      sourceDesc.Format;

	bool recreate = !texture || !texture->resource;
	if (!recreate) {
		recreate = texture->desc.Width != width ||
		           texture->desc.Height != height ||
		           texture->desc.Format != textureFormat;
		if (createSRV && !texture->srv)
			recreate = true;
		if (createUAV && !texture->uav)
			recreate = true;
		if (createRTV && !texture->rtv)
			recreate = true;
	}

	if (recreate) {
		if (ShouldReuseOrdinarySaveResources())
			return false;
		InvalidateVRRenderScaleStereoPresentationPacket(true);
		if (texture && texture->resource &&
			!NeuralRendering::Renderer::Instance().Reset(false, NeuralRendering::BackendRetirementPolicy::RetainHealthyBackend)) {
			static bool loggedUnsafeNeuralTextureReplacement = false;
			LogWarnOnceFmt(
				loggedUnsafeNeuralTextureReplacement,
				"[DLSSNR] Retaining the complete foveated resource set for process lifetime because replacing '{}' could not prove GPU idle; ordinary vendor fallback remains available",
				name ? name : "<unnamed>");
			AbandonFoveatedResourcesUnsafe();
			// Restart after abandoning all resources that may still be referenced.
			return false;
		}
		static bool loggedTextureCreateFailure = false;
		const auto createFailureMessage = [&]() {
			return std::format(
				"[Upscaling] Failed to create foveated texture '{}' ({}x{}); foveated vendor dispatch will fall back this frame",
				name ? name : "<unnamed>",
				width,
				height);
		};
		try {
			texture = CreateTextureFromSource(
				source, width, height, copyBindFlags, createSRV, createUAV,
				name, createRTV, false, textureFormat, sourceDescription);
		} catch (const std::exception& e) {
			LogWarnOnce(loggedTextureCreateFailure, createFailureMessage(), e);
			MarkSubmitStageDeviceLostIfNeeded(e, name ? name : "foveated texture creation");
			texture = nullptr;
			return false;
		} catch (...) {
			LogWarnOnce(loggedTextureCreateFailure, createFailureMessage());
			MarkSubmitStageDeviceLostIfDeviceRemoved(name ? name : "foveated texture creation");
			texture = nullptr;
			return false;
		}
		if (!texture)
			return false;
	}

	static bool loggedTextureViewFailure = false;
	const auto viewFailureMessage = [&]() {
		return std::format(
			"[Upscaling] Failed to create foveated texture views for '{}'; foveated vendor dispatch will fall back this frame",
			name ? name : "<unnamed>");
	};
	try {
		if (createRTV && !texture->rtv) {
			D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = texture->desc.Format;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			rtvDesc.Texture2D.MipSlice = 0;
			texture->CreateRTV(rtvDesc);
		}

		if (createSRV && !texture->srv) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = texture->desc.Format;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MostDetailedMip = 0;
			srvDesc.Texture2D.MipLevels = 1;
			texture->CreateSRV(srvDesc);
		}

		if (createUAV && !texture->uav) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = texture->desc.Format;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D.MipSlice = 0;
			texture->CreateUAV(uavDesc);
		}
	} catch (const std::exception& e) {
		LogWarnOnce(loggedTextureViewFailure, viewFailureMessage(), e);
		MarkSubmitStageDeviceLostIfNeeded(e, name ? name : "foveated texture view creation");
		texture = nullptr;
		return false;
	} catch (...) {
		LogWarnOnce(loggedTextureViewFailure, viewFailureMessage());
		MarkSubmitStageDeviceLostIfDeviceRemoved(name ? name : "foveated texture view creation");
		texture = nullptr;
		return false;
	}

	return true;
}

namespace
{
	DXGI_FORMAT RawDepthViewFormat(DXGI_FORMAT a_format) noexcept
	{
		switch (a_format) {
		case DXGI_FORMAT_R24G8_TYPELESS:
		case DXGI_FORMAT_D24_UNORM_S8_UINT:
			return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		case DXGI_FORMAT_R32G8X24_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
			return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		case DXGI_FORMAT_R32_TYPELESS:
		case DXGI_FORMAT_D32_FLOAT:
			return DXGI_FORMAT_R32_FLOAT;
		case DXGI_FORMAT_R16_TYPELESS:
		case DXGI_FORMAT_D16_UNORM:
			return DXGI_FORMAT_R16_UNORM;
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
		case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
		case DXGI_FORMAT_R32_FLOAT:
		case DXGI_FORMAT_R16_UNORM:
			return a_format;
		default:
			return DXGI_FORMAT_UNKNOWN;
		}
	}
}

bool Upscaling::CopyRawDepthRegion(ID3D11Resource* source, Texture2D& destination,
	const D3D11_BOX& sourceBox, UINT destinationX, UINT destinationY)
{
	auto* context = globals::d3d::context;
	auto* device = globals::d3d::device;
	D3D11_TEXTURE2D_DESC sourceDesc{};
	if (!context || !device || !source || !destination.resource || !destination.uav ||
		!TryGetTexture2DDesc(source, sourceDesc) || sourceDesc.SampleDesc.Count != 1 ||
		sourceDesc.ArraySize != 1 || sourceDesc.MipLevels != 1 ||
		destination.desc.Format != DXGI_FORMAT_R32_FLOAT ||
		sourceBox.front != 0 || sourceBox.back != 1 ||
		sourceBox.right <= sourceBox.left || sourceBox.bottom <= sourceBox.top ||
		sourceBox.right > sourceDesc.Width || sourceBox.bottom > sourceDesc.Height ||
		destinationX > destination.desc.Width || destinationY > destination.desc.Height ||
		sourceBox.right - sourceBox.left > destination.desc.Width - destinationX ||
		sourceBox.bottom - sourceBox.top > destination.desc.Height - destinationY ||
		GetCOMIdentityAddress(source) == GetCOMIdentityAddress(destination.resource.get()))
		return false;
	// Copy/dispatch must not inherit an actor's occlusion predicate. Preserve
	// the caller's state across both the shader path and ordinary R32 copies.
	winrt::com_ptr<ID3D11Predicate> previousPredicate;
	BOOL previousPredicateValue = FALSE;
	context->GetPredication(previousPredicate.put(), &previousPredicateValue);
	if (previousPredicate)
		context->SetPredication(nullptr, FALSE);
	auto restorePredicate = ScopeExit([&]() {
		if (previousPredicate)
			context->SetPredication(previousPredicate.get(), previousPredicateValue);
	});
	// Ordinary R32 intermediates support subrectangle copies. Depth/stencil
	// sources require shader extraction; their partial CopySubresourceRegion is
	// invalid even when their typeless DXGI family matches the destination.
	if (sourceDesc.Format == DXGI_FORMAT_R32_FLOAT &&
		(sourceDesc.BindFlags & D3D11_BIND_DEPTH_STENCIL) == 0) {
		context->CopySubresourceRegion(destination.resource.get(), 0,
			destinationX, destinationY, 0, source, 0, &sourceBox);
		return true;
	}
	const auto viewFormat = RawDepthViewFormat(sourceDesc.Format);
	if (viewFormat == DXGI_FORMAT_UNKNOWN || (sourceDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0)
		return false;
	if (!copyRawDepthRegionCS)
		copyRawDepthRegionCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
			L"Data\\Shaders\\DLSS5DepthRegionCS.hlsl", {}, "cs_5_0")));
	if (!copyRawDepthRegionCS)
		return false;
	if (!copyRawDepthRegionCB) {
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(std::uint32_t) * 8u;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		if (FAILED(device->CreateBuffer(&desc, nullptr, copyRawDepthRegionCB.put())))
			return false;
	}
	winrt::com_ptr<ID3D11Resource> cachedSource;
	if (copyRawDepthRegionSourceSRV)
		copyRawDepthRegionSourceSRV->GetResource(cachedSource.put());
	if (GetCOMIdentityAddress(cachedSource.get()) != GetCOMIdentityAddress(source)) {
		copyRawDepthRegionSourceSRV = nullptr;
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		desc.Format = viewFormat;
		desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		desc.Texture2D.MipLevels = 1;
		if (FAILED(device->CreateShaderResourceView(source, &desc, copyRawDepthRegionSourceSRV.put())))
			return false;
	}
	ID3D11ComputeShader* previousShader = nullptr;
	std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> previousInstances{};
	UINT previousInstanceCount = static_cast<UINT>(previousInstances.size());
	ID3D11Buffer* previousBuffer = nullptr;
	ID3D11ShaderResourceView* previousSource = nullptr;
	ID3D11UnorderedAccessView* previousOutput = nullptr;
	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> previousTargets{};
	ID3D11DepthStencilView* previousDepth = nullptr;
	context->CSGetShader(&previousShader, previousInstances.data(), &previousInstanceCount);
	context->CSGetConstantBuffers(0, 1, &previousBuffer);
	context->CSGetShaderResources(0, 1, &previousSource);
	context->CSGetUnorderedAccessViews(0, 1, &previousOutput);
	context->OMGetRenderTargets(static_cast<UINT>(previousTargets.size()), previousTargets.data(), &previousDepth);
	auto restore = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSource = nullptr;
		ID3D11UnorderedAccessView* nullOutput = nullptr;
		context->CSSetShaderResources(0, 1, &nullSource);
		context->CSSetUnorderedAccessViews(0, 1, &nullOutput, nullptr);
		context->CSSetShader(previousShader, previousInstances.data(), previousInstanceCount);
		context->CSSetConstantBuffers(0, 1, &previousBuffer);
		context->CSSetShaderResources(0, 1, &previousSource);
		context->CSSetUnorderedAccessViews(0, 1, &previousOutput, nullptr);
		context->OMSetRenderTargets(static_cast<UINT>(previousTargets.size()), previousTargets.data(), previousDepth);
		if (previousShader)
			previousShader->Release();
		for (UINT i = 0; i < previousInstanceCount; ++i)
			if (previousInstances[i])
				previousInstances[i]->Release();
		if (previousBuffer)
			previousBuffer->Release();
		if (previousSource)
			previousSource->Release();
		if (previousOutput)
			previousOutput->Release();
		for (auto* target : previousTargets)
			if (target)
				target->Release();
		if (previousDepth)
			previousDepth->Release();
	});
	context->OMSetRenderTargets(0, nullptr, nullptr);
	ID3D11UnorderedAccessView* nullOutput = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &nullOutput, nullptr);
	const std::array<std::uint32_t, 8> constants{
		sourceBox.left, sourceBox.top, destinationX, destinationY,
		sourceBox.right - sourceBox.left, sourceBox.bottom - sourceBox.top, 0u, 0u
	};
	context->UpdateSubresource(copyRawDepthRegionCB.get(), 0, nullptr, constants.data(), 0, 0);
	ID3D11Buffer* buffer = copyRawDepthRegionCB.get();
	ID3D11ShaderResourceView* sourceView = copyRawDepthRegionSourceSRV.get();
	ID3D11UnorderedAccessView* destinationView = destination.uav.get();
	context->CSSetShader(copyRawDepthRegionCS.get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &buffer);
	context->CSSetShaderResources(0, 1, &sourceView);
	context->CSSetUnorderedAccessViews(0, 1, &destinationView, nullptr);
	{
		CS_GPU_PASS("Upscaling::RawDepthRegion");
		context->Dispatch((constants[4] + 7u) / 8u, (constants[5] + 7u) / 8u, 1);
	}
	return true;
}

bool Upscaling::EnsureFoveatedDepthGuideSRV(Texture2D& texture, const char* name)
{
	if (texture.srv)
		return true;
	const auto viewFormat = RawDepthViewFormat(texture.desc.Format);

	static bool loggedUnsupportedFormat = false;
	if (viewFormat == DXGI_FORMAT_UNKNOWN) {
		LogWarnOnceFmt(
			loggedUnsupportedFormat,
			"[DLSSNR] Depth guide '{}' has unsupported resource format {}; normal DLSS will be preserved",
			name ? name : "<unnamed>",
			static_cast<uint32_t>(texture.desc.Format));
		return false;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = viewFormat;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MostDetailedMip = 0;
	srvDesc.Texture2D.MipLevels = 1;
	static bool loggedViewFailure = false;
	try {
		texture.CreateSRV(srvDesc);
	} catch (const std::exception& e) {
		LogWarnOnceFmt(
			loggedViewFailure,
			"[DLSSNR] Depth guide SRV creation failed for '{}'; normal DLSS will be preserved: {}",
			name ? name : "<unnamed>",
			e.what());
		MarkSubmitStageDeviceLostIfNeeded(e, name ? name : "DLSS Neural Rendering depth guide SRV");
		return false;
	} catch (...) {
		LogWarnOnceFmt(
			loggedViewFailure,
			"[DLSSNR] Depth guide SRV creation failed for '{}'; normal DLSS will be preserved",
			name ? name : "<unnamed>");
		MarkSubmitStageDeviceLostIfDeviceRemoved(name ? name : "DLSS Neural Rendering depth guide SRV");
		return false;
	}

	return texture.srv != nullptr;
}

bool Upscaling::EnsureFoveatedDispatchShaders(bool usePeripheryTAA, bool visualizeMask, const char* context, const char* fallbackAction, DXGI_FORMAT outputFormat)
{
	if (ShouldReuseOrdinarySaveResources()) {
		return ((!usePeripheryTAA && !visualizeMask) || (foveatedPeripheryCS && foveatedPeripheryCB)) &&
		       (!usePeripheryTAA || (peripheryTAACS && peripheryTAACB)) &&
		       (!usePeripheryTAA || (GetFoveatedCenterBlendCS(outputFormat) && foveatedCenterBlendCB)) &&
		       ((usePeripheryTAA || visualizeMask) || (foveatedSpatialCompositeCS && foveatedSpatialCompositeCB));
	}
	const char* contextText = context ? context : "";
	const char* fallbackText = fallbackAction ? fallbackAction : "skipping foveated vendor dispatch";
	static bool loggedFoveatedShaderFailure = false;

	try {
		auto* peripheryCS = (usePeripheryTAA || visualizeMask) ? GetFoveatedPeripheryCS() : nullptr;
		auto* peripheryTAA = usePeripheryTAA ? GetPeripheryTAACS() : nullptr;
		auto* blendCS = usePeripheryTAA ? GetFoveatedCenterBlendCS(outputFormat) : nullptr;
		auto* spatialCompositeCS = (!usePeripheryTAA && !visualizeMask) ? GetFoveatedSpatialCompositeCS() : nullptr;
		return ((!usePeripheryTAA && !visualizeMask) || (peripheryCS && foveatedPeripheryCB)) &&
		       (!usePeripheryTAA || (peripheryTAA && peripheryTAACB)) &&
		       (!usePeripheryTAA || (blendCS && foveatedCenterBlendCB)) &&
		       ((usePeripheryTAA || visualizeMask) || (spatialCompositeCS && foveatedSpatialCompositeCB));
	} catch (const std::exception& e) {
		LogWarnOnceFmt(
			loggedFoveatedShaderFailure,
			"[Upscaling] {}foveated dispatch shader unavailable; {}: {}",
			contextText,
			fallbackText,
			e.what());
		MarkSubmitStageDeviceLostIfNeeded(e, "foveated dispatch shader creation");
		return false;
	} catch (...) {
		LogWarnOnceFmt(
			loggedFoveatedShaderFailure,
			"[Upscaling] {}foveated dispatch shader unavailable; {}",
			contextText,
			fallbackText);
		MarkSubmitStageDeviceLostIfDeviceRemoved("foveated dispatch shader creation");
		return false;
	}
}

void Upscaling::AbandonFoveatedResourcesUnsafe()
{
	foveatedBorrowedInputs = {};
	(void)neuralFinalLdrFramebuffer.release();
	InvalidateFrameScopedUpscalingState();
	// An unproven interop idle leaves every submitted foveated resource alive.
	for (uint32_t eye = 0; eye < 2; ++eye) {
		(void)foveatedCenterColorIn[eye].release();
		(void)foveatedCenterColorOut[eye].release();
		(void)foveatedCenterNeuralOut[eye].release();
		(void)neuralFinalLdrColorIn[eye].release();
		(void)submitNeuralFloatColorIn[eye].release();
		(void)submitNeuralFloatColorOut[eye].release();
		(void)submitNeuralFloatStagedOut[eye].release();
		(void)neuralFullResolutionDepth[eye].release();
		(void)neuralFullResolutionMotionVectors[eye].release();
		(void)foveatedCenterDepth[eye].release();
		(void)foveatedCenterMotionVectors[eye].release();
		(void)foveatedCenterReactiveMask[eye].release();
		(void)foveatedCenterTransparencyMask[eye].release();
		for (uint32_t history = 0; history < 2; ++history) {
			(void)peripheryTAAHistoryColor[eye][history].release();
			(void)peripheryTAAVelocityHistory[eye][history].release();
			(void)peripheryTAALockHistory[eye][history].release();
		}
		(void)peripheryTAATileBuffer[eye].release();
		peripheryTAATileCapacity[eye] = 0;
		peripheryTAATileCache[eye] = {};
	}
	peripheryTAAHistoryReadIndex = 0;
	peripheryTAAHistory.Reset();
	submitStageFoveatedPeripheryTAAFrame = std::numeric_limits<uint32_t>::max();
	submitStageFoveatedPeripheryTAAEyeReady = {};
	submitStageFoveatedCenterState = {};
	mainFinalLdrNeuralState = {};
	mainFinalLdrPresentationState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	foveatedRectCache = {};

	static bool loggedUnsafeFoveatedAbandon = false;
	if (!loggedUnsafeFoveatedAbandon) {
		loggedUnsafeFoveatedAbandon = true;
		logger::critical(
			"[DLSSNR] Foveated resources intentionally retained because bounded renderer teardown could not prove GPU idle");
	}
}

void Upscaling::DestroyFoveatedResources()
{
	foveatedBorrowedInputs = {};
	InvalidateFrameScopedUpscalingState();
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	NeuralRendering::CharacterRendering::Instance().Invalidate();
	if (!NeuralRendering::Renderer::Instance().Reset())
		AbandonFoveatedResourcesUnsafe();
	neuralFinalLdrFramebuffer.reset();
	for (uint32_t i = 0; i < 2; ++i) {
		foveatedCenterColorIn[i].reset();
		foveatedCenterColorOut[i].reset();
		foveatedCenterNeuralOut[i].reset();
		foveatedCenterNeuralSelected[i].reset();
		neuralFinalLdrColorIn[i].reset();
		submitNeuralFloatColorIn[i].reset();
		submitNeuralFloatColorOut[i].reset();
		submitNeuralFloatStagedOut[i].reset();
		neuralFullResolutionDepth[i].reset();
		neuralFullResolutionMotionVectors[i].reset();
		foveatedCenterDepth[i].reset();
		foveatedCenterMotionVectors[i].reset();
		foveatedCenterReactiveMask[i].reset();
		foveatedCenterTransparencyMask[i].reset();
	}
	submitStageFoveatedCenterState = {};
	mainFinalLdrNeuralState = {};
	mainFinalLdrPresentationState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	foveatedRectCache = {};
	DestroyPeripheryTAAResources();
}
