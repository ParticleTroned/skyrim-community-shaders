#include "Deferred.h"
#include "Features/FoveatedCommon.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/Foveation/ExteriorPolicy.h"
#include "Features/Upscaling/TextureExtent.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/NormalizedCoordinates.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dxgi1_5.h>
#include <exception>
#include <format>
#include <limits>
#include <utility>

using namespace UpscalingDetail;

bool Upscaling::IsPeripheryTAAEnabled(UpscaleMethod a_upscaleMethod) const
{
	return !IsNeuralRenderingEnabled(settings) && IsFoveatedVendorDispatchEnabled(a_upscaleMethod) &&
	       settings.periphery_taa_enable && FoveatedMaskCalibration::HasPeripheryTaaSetup(settings);
}

bool Upscaling::IsPeripheryTAAPathActive(UpscaleMethod a_upscaleMethod) const
{
	// Preview bypasses temporal dispatch without changing the resource layout.
	return IsPeripheryTAAEnabled(a_upscaleMethod);
}

bool Upscaling::PeripheryTAA::EnsureHistory(uint32_t outputWidthPerEye, uint32_t outputHeight, ID3D11Resource* colorSource,
	const UpscalingTextures::TextureSourceDescription* sourceDescription, const auto& regionPlan,
	auto reuseOnly, auto ensureTexture, auto onDiscard, auto onRecreate, auto onFailure)
{
	if (!UpscalingTextures::ValidExtent(outputWidthPerEye, outputHeight) || !colorSource)
		return false;

	UpscalingTextures::TextureSourceDescription colorDescription;
	if (!sourceDescription || !sourceDescription->Matches(colorSource)) {
		if (!colorDescription.Capture(colorSource))
			return false;
		sourceDescription = &colorDescription;
	}
	const auto& colorDesc = sourceDescription->Desc();
	if (!regionPlan.IsValid() || regionPlan.outputWidthPerEye != outputWidthPerEye || regionPlan.outputHeight != outputHeight)
		return false;
	const std::array<float, 8> historyMaskKey{
		regionPlan.centerScale, regionPlan.centerFeather, regionPlan.centerHorizontalScale, regionPlan.peripheryTAAOuterScale,
		regionPlan.eyes[0].centerOffset.x, regionPlan.eyes[0].centerOffset.y,
		regionPlan.eyes[1].centerOffset.x, regionPlan.eyes[1].centerOffset.y
	};
	const auto acceptHistoryGeometry = [&] {
		// Even subpixel mask changes can expose history that a previous exterior tile did not write.
		if (peripheryTAAHistoryMaskKey != historyMaskKey)
			ResetHistory();
		peripheryTAAHistoryMaskKey = historyMaskKey;
	};

	const auto matchesTexture = [](const auto& texture, uint32_t width, uint32_t height, DXGI_FORMAT format) {
		return texture && texture->resource && texture->srv && texture->uav &&
		       texture->desc.Width == width && texture->desc.Height == height &&
		       texture->desc.Format == format;
	};
	if (reuseOnly()) {
		// Check both eyes before any history ownership can change during the save grace.
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const auto& required = regionPlan.eyes[eye].peripheryTAAHistoryOutput;
			const auto& active = peripheryTAAHistoryRects[eye];
			if (!required.IsValid() || required.maxX > outputWidthPerEye || required.maxY > outputHeight ||
				active.minX != required.minX || active.minY != required.minY ||
				active.maxX != required.maxX || active.maxY != required.maxY) {
				return false;
			}
			for (uint32_t slot = 0; slot < 2; ++slot) {
				if (!matchesTexture(peripheryTAAHistoryColor[eye][slot], required.Width(), required.Height(), colorDesc.Format) ||
					!matchesTexture(peripheryTAAVelocityHistory[eye][slot], required.Width(), required.Height(), DXGI_FORMAT_R16G16_FLOAT) ||
					!matchesTexture(peripheryTAALockHistory[eye][slot], required.Width(), required.Height(), DXGI_FORMAT_R16_FLOAT)) {
					return false;
				}
			}
		}
		acceptHistoryGeometry();
		return true;
	}

	bool recreatedResources = false;
	static bool loggedPeripheryTAAResourceFailure = false;
	static constexpr const char* kHistoryColorNames[2][2]{
		{ "Upscale_PeripheryTAA_HistoryColor_Left_0", "Upscale_PeripheryTAA_HistoryColor_Left_1" },
		{ "Upscale_PeripheryTAA_HistoryColor_Right_0", "Upscale_PeripheryTAA_HistoryColor_Right_1" },
	};

	try {
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const char* suffix = eye == 0 ? "Left" : "Right";
			const auto& historyRect = regionPlan.eyes[eye].peripheryTAAHistoryOutput;
			if (!historyRect.IsValid() || historyRect.maxX > outputWidthPerEye || historyRect.maxY > outputHeight) {
				onDiscard();
				return false;
			}
			const uint32_t historyWidth = historyRect.Width();
			const uint32_t historyHeight = historyRect.Height();
			const auto& activeHistoryRect = peripheryTAAHistoryRects[eye];
			recreatedResources = recreatedResources ||
			                     activeHistoryRect.minX != historyRect.minX ||
			                     activeHistoryRect.minY != historyRect.minY ||
			                     activeHistoryRect.maxX != historyRect.maxX ||
			                     activeHistoryRect.maxY != historyRect.maxY;

			for (uint32_t historySlot = 0; historySlot < 2; ++historySlot) {
				auto& historyColorTexture = peripheryTAAHistoryColor[eye][historySlot];
				const bool recreateHistoryColor = !matchesTexture(historyColorTexture, historyWidth, historyHeight, colorDesc.Format);
				recreatedResources = recreatedResources || recreateHistoryColor;

				if (recreateHistoryColor && !ensureTexture(
												historyColorTexture,
												colorSource,
												historyWidth,
												historyHeight,
												false,
												true,
												true,
												false,
												kHistoryColorNames[eye][historySlot], DXGI_FORMAT_UNKNOWN, sourceDescription)) {
					onDiscard();
					return false;
				}

				auto& velocityTexture = peripheryTAAVelocityHistory[eye][historySlot];
				const bool recreateVelocity = !matchesTexture(velocityTexture, historyWidth, historyHeight, DXGI_FORMAT_R16G16_FLOAT);
				if (recreateVelocity) {
					velocityTexture = CreateNamedTexture2D(
						historyWidth,
						historyHeight,
						DXGI_FORMAT_R16G16_FLOAT,
						true,
						true,
						false,
						(std::format("Upscale_PeripheryTAA_Velocity_{}_{}", suffix, historySlot)).c_str());
					recreatedResources = true;
				}

				auto& lockTexture = peripheryTAALockHistory[eye][historySlot];
				const bool recreateLock = !matchesTexture(lockTexture, historyWidth, historyHeight, DXGI_FORMAT_R16_FLOAT);
				if (recreateLock) {
					lockTexture = CreateNamedTexture2D(
						historyWidth,
						historyHeight,
						DXGI_FORMAT_R16_FLOAT,
						true,
						true,
						false,
						(std::format("Upscale_PeripheryTAA_Lock_{}_{}", suffix, historySlot)).c_str());
					recreatedResources = true;
				}
			}
			peripheryTAAHistoryRects[eye] = historyRect;
		}
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedPeripheryTAAResourceFailure,
			"[Upscaling] Failed to create Periphery TAA resources; foveated vendor dispatch will fall back this frame",
			e);
		onFailure(&e, "Periphery TAA resource creation");
		onDiscard();
		return false;
	} catch (...) {
		LogWarnOnce(
			loggedPeripheryTAAResourceFailure,
			"[Upscaling] Failed to create Periphery TAA resources; foveated vendor dispatch will fall back this frame");
		onFailure(nullptr, "Periphery TAA resource creation");
		onDiscard();
		return false;
	}

	acceptHistoryGeometry();
	if (recreatedResources) {
		// Any recreated history surface invalidates temporal continuity.
		ResetHistory();
		onRecreate();
	}

	return true;
}

bool Upscaling::EnsurePeripheryTAAResources(uint32_t outputWidthPerEye, uint32_t outputHeight, ID3D11Resource* colorSource,
	const UpscalingTextures::TextureSourceDescription* sourceDescription)
{
	return peripheryHistory.EnsureHistory(outputWidthPerEye, outputHeight, colorSource, sourceDescription, foveatedRectCache.Plan(), [this] { return ShouldReuseOrdinarySaveResources(); }, [this](auto&&... args) { return EnsureFoveatedTexture(std::forward<decltype(args)>(args)...); }, [this] { DestroyPeripheryTAAResources(); }, [this] { InvalidateVRRenderScaleStereoPresentationPacket(true); }, [this](const std::exception* failure, const char* context) {
			if (failure)
				MarkSubmitStageDeviceLostIfNeeded(*failure, context);
			else
				MarkSubmitStageDeviceLostIfDeviceRemoved(context); });
}

bool Upscaling::PeripheryTAA::EnsureTileBuffer(uint32_t eyeIndex, uint32_t tileCapacity, auto reuseOnly, auto onFailure)
{
	if (eyeIndex >= 2 || tileCapacity == 0)
		return false;
	if (tileCapacity > std::numeric_limits<uint32_t>::max() / sizeof(PeripheryTAATile))
		return false;

	auto& tileBuffer = peripheryTAATileBuffer[eyeIndex];
	auto& tileCapacityCurrent = peripheryTAATileCapacity[eyeIndex];
	if (tileBuffer && tileCapacityCurrent >= tileCapacity && tileBuffer->srv)
		return true;
	if (reuseOnly())
		return false;

	D3D11_BUFFER_DESC sbDesc{};
	sbDesc.Usage = D3D11_USAGE_DYNAMIC;
	sbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	sbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	sbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	sbDesc.StructureByteStride = sizeof(PeripheryTAATile);
	sbDesc.ByteWidth = static_cast<uint32_t>(sizeof(PeripheryTAATile) * tileCapacity);

	static bool loggedTileBufferFailure = false;
	try {
		auto replacement = eastl::make_unique<Buffer>(sbDesc, nullptr,
			eyeIndex == 0 ? "Upscaling::PeripheryTilesLeft" : "Upscaling::PeripheryTilesRight");

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = tileCapacity;
		replacement->CreateSRV(srvDesc);
		if (!replacement->srv)
			return false;
		tileBuffer = std::move(replacement);
		tileCapacityCurrent = tileCapacity;
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedTileBufferFailure,
			"[Upscaling] Failed to create Periphery TAA tile buffer; foveated vendor dispatch will fall back this frame",
			e);
		onFailure(&e, "Periphery TAA tile buffer creation");
		return false;
	} catch (...) {
		LogWarnOnce(
			loggedTileBufferFailure,
			"[Upscaling] Failed to create Periphery TAA tile buffer; foveated vendor dispatch will fall back this frame");
		onFailure(nullptr, "Periphery TAA tile buffer creation");
		return false;
	}

	peripheryTAATileCache[eyeIndex].uploaded = false;
	return true;
}

bool Upscaling::EnsurePeripheryTAATileBuffer(uint32_t eyeIndex, uint32_t tileCapacity)
{
	return peripheryHistory.EnsureTileBuffer(eyeIndex, tileCapacity, [this] { return ShouldReuseOrdinarySaveResources(); }, [this](const std::exception* failure, const char* context) {
			if (failure)
				MarkSubmitStageDeviceLostIfNeeded(*failure, context);
			else
				MarkSubmitStageDeviceLostIfDeviceRemoved(context); });
}

bool Upscaling::PeripheryTAA::BuildTiles(uint32_t eyeIndex, uint32_t outputWidth, uint32_t outputHeight, float centerScale, float centerFeather, float taaOuterScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY, uint32_t coveragePadding, uint32_t& outTileCount, bool discardExterior, uint32_t exteriorSupportPadding, auto ensureBuffer)
{
	static_assert(!UpscalingTextures::ValidExtent(PeripheryTAATile::kExteriorFill, 1u));
	static_assert(sizeof(PeripheryTAATile) == sizeof(uint32_t) * 2u);
	outTileCount = 0;
	if (eyeIndex >= 2 || !UpscalingTextures::ValidExtent(outputWidth, outputHeight) ||
		!FoveatedRegionPlan::IsValidMaskOffset({ centerOffsetX, centerOffsetY }) ||
		coveragePadding > FoveatedRegionPlan::kDefaultPeripheryHistoryPadding)
		return false;

	const uint32_t tileSize = static_cast<uint32_t>(FoveatedCommon::kThreadGroupSize);
	const uint32_t tileColumns = (outputWidth + tileSize - 1u) / tileSize;
	const uint32_t tileRows = (outputHeight + tileSize - 1u) / tileSize;
	if (tileColumns != 0 && tileRows > (std::numeric_limits<uint32_t>::max() / tileColumns))
		return false;
	const uint32_t maxTileCount = tileColumns * tileRows;
	if (!ensureBuffer(eyeIndex, maxTileCount))
		return false;

	centerScale = ClampFoveatedCenterScale(centerScale);
	taaOuterScale = ClampPeripheryTAAOuterScaleForCenter(taaOuterScale, centerScale);
	centerHorizontalScale = ClampFoveatedCenterHorizontalScale(centerHorizontalScale);
	// Match the shader's history admission even when the inner transition extends past the fitted outer scale.
	const float normalizedFeather = centerFeather <= 0.0f ? 0.0f : std::max(centerFeather, FoveatedCommon::kMinimumFeather) / (centerScale * 0.5f);
	const float historySupportScale = discardExterior ? std::min(std::max(taaOuterScale, centerScale * (1.0f + normalizedFeather)), 1.0f) : 0.0f;
	exteriorSupportPadding = FoveatedExterior::HistorySupportPadding(exteriorSupportPadding, FoveatedRegionPlan::kDefaultPeripheryHistoryPadding);

	// Subpixel changes can move a coverage edge across a thread group boundary.
	const PeripheryTAATileCacheKey cacheKey{
		outputWidth, outputHeight, coveragePadding, centerScale, taaOuterScale, centerHorizontalScale, centerOffsetX, centerOffsetY, historySupportScale, discardExterior, exteriorSupportPadding
	};
	auto& cacheState = peripheryTAATileCache[eyeIndex];
	if (!cacheState.valid || cacheState.key != cacheKey) {
		try {
			cacheState.tiles.reserve(maxTileCount);
		} catch (const std::exception& e) {
			static bool loggedTileAllocationFailure = false;
			LogWarnOnce(loggedTileAllocationFailure, "[Upscaling] Failed to reserve Periphery TAA tiles", e);
			return false;
		}
		cacheState.tiles.clear();

		const float2 centerOffset{ centerOffsetX, centerOffsetY };
		const FoveatedExterior::Mask historySupport{ historySupportScale, 0.0f, centerHorizontalScale, centerOffset };
		const auto coverageBounds = FoveatedRegionPlan::ExpandRect(
			FoveatedRegionPlan::BuildCenteredOutputRect(outputWidth, outputHeight, taaOuterScale, 0.0f, centerHorizontalScale, centerOffset),
			coveragePadding,
			outputWidth,
			outputHeight);
		const bool rectangular = coveragePadding > 0 && coverageBounds.IsValid();
		const uint32_t startX = rectangular ? coverageBounds.minX / tileSize * tileSize : 0;
		const uint32_t startY = rectangular ? coverageBounds.minY / tileSize * tileSize : 0;
		const uint32_t endX = rectangular ? coverageBounds.maxX : outputWidth;
		const uint32_t endY = rectangular ? coverageBounds.maxY : outputHeight;
		for (uint32_t tileY = startY; tileY < endY; tileY += tileSize) {
			const uint32_t maxY = std::min(tileY + tileSize, outputHeight);
			for (uint32_t tileX = startX; tileX < endX; tileX += tileSize) {
				const uint32_t maxX = std::min(tileX + tileSize, outputWidth);
				if (!rectangular) {
					const float outerMinDistance = FoveatedMaskTileMinDistance(tileX, tileY, maxX, maxY, outputWidth, outputHeight, taaOuterScale, centerHorizontalScale, centerOffsetX, centerOffsetY);
					if (outerMinDistance > 1.0f + 1e-4f)
						continue;
				}

				const uint32_t centerTestMinX = tileX > coveragePadding ? tileX - coveragePadding : 0u;
				const uint32_t centerTestMinY = tileY > coveragePadding ? tileY - coveragePadding : 0u;
				const uint32_t centerTestMaxX = std::min(outputWidth, maxX + coveragePadding);
				const uint32_t centerTestMaxY = std::min(outputHeight, maxY + coveragePadding);
				const float centerMaxDistance = FoveatedMaskTileMaxDistance(centerTestMinX, centerTestMinY, centerTestMaxX, centerTestMaxY, outputWidth, outputHeight, centerScale, centerHorizontalScale, centerOffsetX, centerOffsetY);
				if (centerMaxDistance <= 1.0f - 1e-4f)
					continue;

				const bool fillOnly = discardExterior && FoveatedExterior::RectIsOutsideProtectedMask(
					tileX, tileY, maxX, maxY, outputWidth, outputHeight, historySupport, exteriorSupportPadding);
				cacheState.tiles.push_back({ tileX | (fillOnly ? PeripheryTAATile::kExteriorFill : 0u), tileY });
			}
		}

		cacheState.key = cacheKey;
		cacheState.tileCount = static_cast<uint32_t>(cacheState.tiles.size());
		cacheState.valid = true;
		cacheState.uploaded = false;
	}

	outTileCount = cacheState.tileCount;
	if (outTileCount == 0)
		return true;
	if (cacheState.uploaded)
		return true;

	auto context = globals::d3d::context;
	auto& tileBuffer = peripheryTAATileBuffer[eyeIndex];
	const uint32_t tileCapacity = peripheryTAATileCapacity[eyeIndex];
	if (!context || !tileBuffer || !tileBuffer->resource || tileCapacity < outTileCount)
		return false;

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(tileBuffer->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return false;
	const size_t bytes = sizeof(PeripheryTAATile) * outTileCount;
	cacheState.uploaded = mapped.pData && memcpy_s(mapped.pData, sizeof(PeripheryTAATile) * tileCapacity, cacheState.tiles.data(), bytes) == 0;
	context->Unmap(tileBuffer->resource.get(), 0);
	return cacheState.uploaded;
}

bool Upscaling::BuildPeripheryTAATileList(uint32_t eyeIndex, uint32_t outputWidth, uint32_t outputHeight, float centerScale, float taaOuterScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY, uint32_t coveragePadding, uint32_t& outTileCount, bool discardExterior, uint32_t exteriorSupportPadding)
{
	return peripheryHistory.BuildTiles(eyeIndex, outputWidth, outputHeight, centerScale, GetNormalFoveatedBlendFeather(settings, true), taaOuterScale, centerHorizontalScale,
		centerOffsetX, centerOffsetY, coveragePadding, outTileCount, discardExterior, exteriorSupportPadding,
		[this](uint32_t eye, uint32_t capacity) { return EnsurePeripheryTAATileBuffer(eye, capacity); });
}

void Upscaling::PeripheryTAA::AbandonEye(uint32_t eye)
{
	for (uint32_t history = 0; history < 2; ++history) {
		(void)peripheryTAAHistoryColor[eye][history].release();
		(void)peripheryTAAVelocityHistory[eye][history].release();
		(void)peripheryTAALockHistory[eye][history].release();
	}
	(void)peripheryTAATileBuffer[eye].release();
	peripheryTAATileCapacity[eye] = 0;
	peripheryTAATileCache[eye] = {};
}

void Upscaling::PeripheryTAA::Destroy()
{
	for (uint32_t eye = 0; eye < 2; ++eye) {
		for (uint32_t historySlot = 0; historySlot < 2; ++historySlot) {
			peripheryTAAHistoryColor[eye][historySlot].reset();
			peripheryTAAVelocityHistory[eye][historySlot].reset();
			peripheryTAALockHistory[eye][historySlot].reset();
		}
		peripheryTAATileBuffer[eye].reset();
		peripheryTAATileCapacity[eye] = 0;
		peripheryTAATileCache[eye] = {};
		peripheryTAAHistoryRects[eye] = {};
	}
	peripheryTAAHistoryMaskKey = {};
	ResetHistory();
}

void Upscaling::DestroyPeripheryTAAResources()
{
	InvalidateFrameScopedUpscalingState();
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	peripheryHistory.Destroy();
}

bool Upscaling::DispatchPeripheryTAAPass(ID3D11ShaderResourceView* currentColorSRV, ID3D11ShaderResourceView* currentDepthSRV, ID3D11ShaderResourceView* currentMotionVectorSRV,
	ID3D11ShaderResourceView* currentReactiveSRV, ID3D11ShaderResourceView* currentTransparencySRV, ID3D11ShaderResourceView* historyColorSRV,
	ID3D11ShaderResourceView* historyVelocitySRV, ID3D11ShaderResourceView* historyLockSRV, ID3D11UnorderedAccessView* outputColorUAV, ID3D11UnorderedAccessView* outputHistoryColorUAV,
	ID3D11UnorderedAccessView* outputVelocityUAV, ID3D11UnorderedAccessView* outputLockUAV, ID3D11ShaderResourceView* tileListSRV, uint32_t tileCount,
	uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth,
	uint32_t outputHeight, const FoveatedRegionPlan::Rect& historyRect, uint32_t outputOffsetX, uint32_t outputOffsetY, uint32_t dispatchWidth, uint32_t dispatchHeight, const float4x4& currentViewProjInverse,
	const float4x4& previousViewProj, const float4& currentCameraPosAdjust, const float4& previousCameraPosAdjust, bool resetHistory, float centerScale, float centerHorizontalScale, float centerOffsetX, float centerOffsetY,
	float inputTextureScaleX, float inputTextureScaleY, float inputTextureOffsetX, float inputTextureOffsetY, bool discardExterior, uint32_t exteriorSupportPadding)
{
	// This custom periphery-only TAA path adapts MIT-licensed ideas from:
	// - Godot's TAA resolve / Spartan Engine lineage (taa_resolve.glsl, copyright Panos Karabelas)
	// - AMD FidelityFX FSR2/FSR3 lock/reactivity/luminance-instability heuristics.
	// - Temporal AA survey background: Yang, Liu, Salvi, "A Survey of Temporal Antialiasing Techniques" (2020).
	// The implementation below is purpose-built for CSX VR periphery resolve and is not a verbatim copy.
	auto* peripheryTAA = GetPeripheryTAACS();
	if (!peripheryTAA || !peripheryTAACB)
		return false;
	if (!currentColorSRV || !currentDepthSRV || !currentMotionVectorSRV || !currentReactiveSRV || !currentTransparencySRV)
		return false;
	if (!historyColorSRV || !historyVelocitySRV || !historyLockSRV)
		return false;
	if (!outputColorUAV || !outputHistoryColorUAV || !outputVelocityUAV || !outputLockUAV)
		return false;
	if (!inputWidth || !inputHeight || !outputWidth || !outputHeight || !historyRect.IsValid() ||
		historyRect.maxX > outputWidth || historyRect.maxY > outputHeight)
		return false;
	const bool useTileList = tileListSRV && tileCount > 0;
	if (!useTileList && (!dispatchWidth || !dispatchHeight))
		return false;

	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!context || !deferred || !deferred->linearSampler)
		return false;

	uint32_t dispatchGroupsX = 0;
	uint32_t dispatchGroupsY = 0;
	if (useTileList) {
		dispatchGroupsX = std::min(tileCount, 65535u);
		dispatchGroupsY = (tileCount + dispatchGroupsX - 1u) / dispatchGroupsX;
		outputOffsetX = 0;
		outputOffsetY = 0;
		dispatchWidth = tileCount;
		dispatchHeight = 1;
	} else {
		if (outputOffsetX >= outputWidth || outputOffsetY >= outputHeight)
			return false;

		dispatchWidth = std::min(dispatchWidth, outputWidth - outputOffsetX);
		dispatchHeight = std::min(dispatchHeight, outputHeight - outputOffsetY);
		if (!dispatchWidth || !dispatchHeight)
			return false;

		dispatchGroupsX = (dispatchWidth + 7u) >> 3;
		dispatchGroupsY = (dispatchHeight + 7u) >> 3;
	}

	PeripheryTAACB cbData{};
	cbData.outputDim = { static_cast<float>(outputWidth), static_cast<float>(outputHeight) };
	cbData.invOutputDim = {
		outputWidth > 0 ? 1.0f / static_cast<float>(outputWidth) : 0.0f,
		outputHeight > 0 ? 1.0f / static_cast<float>(outputHeight) : 0.0f
	};
	cbData.inputDim = { static_cast<float>(inputWidth), static_cast<float>(inputHeight) };
	cbData.invInputDim = {
		inputWidth > 0 ? 1.0f / static_cast<float>(inputWidth) : 0.0f,
		inputHeight > 0 ? 1.0f / static_cast<float>(inputHeight) : 0.0f
	};
	const auto inputTextureRegion = FoveatedRegionPlan::ClampNormalizedTextureRegion(inputTextureScaleX, inputTextureScaleY, inputTextureOffsetX, inputTextureOffsetY);
	cbData.inputTextureScale = inputTextureRegion.scale;
	cbData.inputTextureOffset = inputTextureRegion.offset;
	cbData.dispatchDim = { static_cast<float>(dispatchWidth), static_cast<float>(dispatchHeight) };
	cbData.outputOffset = { static_cast<float>(outputOffsetX), static_cast<float>(outputOffsetY) };
	cbData.jitter = GetJitterForDispatch();
	cbData.centerOffset = { centerOffsetX, centerOffsetY };
	centerScale = ClampFoveatedCenterScale(centerScale);
	centerHorizontalScale = ClampFoveatedCenterHorizontalScale(centerHorizontalScale);
	const float centerFeather = GetNormalFoveatedBlendFeather(settings, true);
	const float taaOuterScale = ClampPeripheryTAAOuterScaleForCenter(
		settings.periphery_taa_outer_scale,
		centerScale);
	const float2 centerOffset{ centerOffsetX, centerOffsetY };
	const auto taaColorWriteBounds = FoveatedRegionPlan::BuildCenteredOutputRect(
		outputWidth,
		outputHeight,
		taaOuterScale,
		0.0f,
		centerHorizontalScale,
		centerOffset);
	cbData.tuning0 = {
		centerScale,
		centerFeather,
		resetHistory ? 1.0f : 0.0f,
		taaOuterScale
	};
	cbData.tuning1 = {
		peripheryHistory.HasHistory() && !resetHistory ? 1.0f : 0.0f,
		centerHorizontalScale,
		useTileList ? 1.0f : 0.0f,
		static_cast<float>(dispatchGroupsX)
	};
	cbData.tuning2 = {
		1.0f,
		1.25f,
		0.10f,
		0.92f
	};
	cbData.tuning3 = {
		static_cast<float>(taaColorWriteBounds.minX),
		static_cast<float>(taaColorWriteBounds.minY),
		static_cast<float>(taaColorWriteBounds.maxX),
		static_cast<float>(taaColorWriteBounds.maxY)
	};
	cbData.historyRect = {
		static_cast<float>(historyRect.minX),
		static_cast<float>(historyRect.minY),
		static_cast<float>(historyRect.Width()),
		static_cast<float>(historyRect.Height())
	};
	cbData.currentViewProjInverse = currentViewProjInverse;
	cbData.previousViewProj = previousViewProj;
	cbData.currentCameraPosAdjust = currentCameraPosAdjust;
	cbData.previousCameraPosAdjust = previousCameraPosAdjust;
	cbData.blendTuning = { GetFoveatedBlendFalloff(), discardExterior ? 1.0f : 0.0f,
		static_cast<float>(FoveatedExterior::HistorySupportPadding(exteriorSupportPadding, FoveatedRegionPlan::kDefaultPeripheryHistoryPadding)), 0.0f };
	peripheryTAACB->Update(cbData);

	ID3D11Buffer* cb = peripheryTAACB->CB();
	ID3D11SamplerState* samplers[1] = { deferred->linearSampler };
	ID3D11ShaderResourceView* srvs[9] = {
		currentColorSRV,
		currentDepthSRV,
		currentMotionVectorSRV,
		currentReactiveSRV,
		currentTransparencySRV,
		historyColorSRV,
		historyVelocitySRV,
		historyLockSRV,
		tileListSRV
	};
	ID3D11UnorderedAccessView* uavs[4] = { outputColorUAV, outputVelocityUAV, outputLockUAV, outputHistoryColorUAV };

	context->CSSetShader(peripheryTAA, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetSamplers(0, 1, samplers);
	context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
	context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

	auto state = globals::state;
	if (state && state->frameAnnotations) {
		char buf[64];
		if (useTileList)
			snprintf(buf, sizeof(buf), "Periphery TAA Tiles %u", tileCount);
		else
			snprintf(buf, sizeof(buf), "Periphery TAA Rect %ux%u", dispatchWidth, dispatchHeight);
		state->BeginPerfEvent(buf);
	}
	context->Dispatch(dispatchGroupsX, dispatchGroupsY, 1);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (IsVRRenderScaleGPUPerformanceTelemetryActive()) {
		RecordVRRenderScaleGPUPerformanceCounter(VRRenderScaleGPUPerformanceCounter::PeripheryTAAHistoryDispatches);
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::PeripheryTAAHistoryPixels,
			static_cast<uint64_t>(historyRect.Width()) * historyRect.Height());
		RecordVRRenderScaleGPUPerformanceCounter(
			VRRenderScaleGPUPerformanceCounter::PeripheryTAAFullEyePixels,
			static_cast<uint64_t>(outputWidth) * outputHeight);
	}
#endif
	if (state && state->frameAnnotations)
		state->EndPerfEvent();

	ID3D11ShaderResourceView* nullSRV[9] = {};
	ID3D11UnorderedAccessView* nullUAV[4] = {};
	ID3D11SamplerState* nullSampler[1] = { nullptr };
	ID3D11Buffer* nullCB[1] = { nullptr };
	context->CSSetShaderResources(0, ARRAYSIZE(nullSRV), nullSRV);
	context->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUAV), nullUAV, nullptr);
	context->CSSetSamplers(0, 1, nullSampler);
	context->CSSetConstantBuffers(0, 1, nullCB);
	context->CSSetShader(nullptr, nullptr, 0);
	return true;
}

VRSubmitTemporalSnapshot::Key Upscaling::GetPeripheryTAAHistoryKey(UpscaleMethod a_upscaleMethod, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight) const
{
	if (const auto* snapshot = GetSubmitTemporalSnapshotForDispatch())
		return snapshot->key;
	return {
		.frame = globals::state->frameCount,
		.generation = GetVRVendorEvaluationContractGeneration(a_upscaleMethod),
		.method = static_cast<uint32_t>(a_upscaleMethod),
		.inputWidth = inputWidth,
		.inputHeight = inputHeight,
		.outputWidth = outputWidth,
		.outputHeight = outputHeight,
		.compositorCycle = 0,
		.depthConvention = globals::features::reverseZ.GetConvention(),
		.depthGeneration = globals::features::reverseZ.GetGeneration(),
	};
}
