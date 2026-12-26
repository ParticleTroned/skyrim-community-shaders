#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Hooks.h"
#include "Menu.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/GpuMemoryBudget.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <dxgi1_5.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	Upscaling::VRRenderScaleCommonTargetOffer
	OfferVRRenderScaleCommonTargetResources(
		const Upscaling& a_upscaling)
	{
		Upscaling::VRRenderScaleCommonTargetOffer offer{};
		auto* renderer = globals::game::renderer;
		auto* device = globals::d3d::device;
		if (!renderer || !device)
			return offer;

		auto appendTexture = [&](ID3D11Texture2D* a_texture) {
			if (!a_texture ||
				offer.resourceCount >=
					Upscaling::kVRRenderScaleCommonTargetOfferCapacity) {
				return;
			}

			D3D11_TEXTURE2D_DESC desc{};
			a_texture->GetDesc(&desc);
			constexpr uint32_t sharedFlags =
				D3D11_RESOURCE_MISC_SHARED |
				D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX |
				D3D11_RESOURCE_MISC_SHARED_NTHANDLE |
				D3D11_RESOURCE_MISC_SHARED_DISPLAYABLE |
				D3D11_RESOURCE_MISC_SHARED_EXCLUSIVE_WRITER;
			if (desc.Usage == D3D11_USAGE_IMMUTABLE ||
				desc.CPUAccessFlags != 0 ||
				(desc.MiscFlags & sharedFlags) != 0) {
				return;
			}

			winrt::com_ptr<IDXGIResource> resource;
			if (FAILED(a_texture->QueryInterface(resource.put())) || !resource)
				return;
			const std::uintptr_t identity =
				GetCOMIdentityAddress(resource.get());
			if (identity == 0)
				return;
			for (uint32_t index = 0;
				index < a_upscaling.vrRenderScalePoisonedOfferedResourceCount;
				++index) {
				if (GetCOMIdentityAddress(
						a_upscaling.vrRenderScalePoisonedOfferedResources[index].get()) ==
					identity) {
					return;
				}
			}
			for (uint32_t index = 0; index < offer.resourceCount; ++index) {
				if (offer.identities[index] == identity)
					return;
			}
			offer.identities[offer.resourceCount] = identity;
			offer.resources[offer.resourceCount] = std::move(resource);
			++offer.resourceCount;
		};
		auto appendRenderTarget =
			[&](RE::RENDER_TARGETS::RENDER_TARGET a_target) {
				const auto& target =
					renderer->GetRuntimeData().renderTargets[a_target];
				appendTexture(REX::W32::AsReal(target.texture));
				appendTexture(REX::W32::AsReal(target.textureCopy));
			};

		for (const auto target : kVRRenderScaleEngineSizedTargets)
			appendRenderTarget(target);
		for (const auto target : kVRRenderScaleDisplaySizedTargets)
			appendRenderTarget(target);
		for (const auto target : kVRRenderScaleDeferredTargets)
			appendRenderTarget(target);
		appendRenderTarget(RE::RENDER_TARGETS::kUNDERWATER_MASK);

		const auto& depthStencils =
			renderer->GetDepthStencilData().depthStencils;
		appendTexture(
			REX::W32::AsReal(depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture));
		appendTexture(
			REX::W32::AsReal(depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY].texture));
		if (offer.resourceCount == 0) {
			offer.result = E_FAIL;
			return offer;
		}

		std::array<IDXGIResource*,
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
			rawResources{};
		for (uint32_t index = 0; index < offer.resourceCount; ++index)
			rawResources[index] = offer.resources[index].get();

		if (SUCCEEDED(device->QueryInterface(offer.device4.put())) &&
			offer.device4) {
			offer.result = offer.device4->OfferResources1(
				offer.resourceCount,
				rawResources.data(),
				DXGI_OFFER_RESOURCE_PRIORITY_LOW,
				static_cast<DXGI_OFFER_RESOURCE_FLAGS>(0));
			if (SUCCEEDED(offer.result)) {
				offer.api =
					Upscaling::VRRenderScaleCommonTargetOfferAPI::Device4;
				offer.usedDecommit = false;
			}
			return offer;
		}

		if (SUCCEEDED(device->QueryInterface(offer.device2.put())) &&
			offer.device2) {
			offer.result = offer.device2->OfferResources(
				offer.resourceCount,
				rawResources.data(),
				DXGI_OFFER_RESOURCE_PRIORITY_LOW);
			if (SUCCEEDED(offer.result)) {
				offer.api =
					Upscaling::VRRenderScaleCommonTargetOfferAPI::Device2;
			}
		}
		return offer;
	}

	std::vector<std::string> GetVRRenderScaleRenderTargetProbeNames(uint64_t a_mask)
	{
		std::vector<std::string> names;
		for (std::size_t index = 0; index < kVRRenderScaleEngineSizedTargets.size(); ++index) {
			if ((a_mask & (1ull << index)) != 0)
				names.emplace_back(magic_enum::enum_name(kVRRenderScaleEngineSizedTargets[index]));
		}
		if ((a_mask & (1ull << kVRRenderScaleFramebufferProbeIndex)) != 0)
			names.emplace_back("VR_FRAMEBUFFER");
		if ((a_mask & (1ull << kVRRenderScaleDepthMainProbeIndex)) != 0)
			names.emplace_back("DEPTH_MAIN");
		if ((a_mask & (1ull << kVRRenderScaleDepthCopyProbeIndex)) != 0)
			names.emplace_back("DEPTH_MAIN_COPY");
		if ((a_mask & (1ull << kVRRenderScaleUnderwaterProbeIndex)) != 0)
			names.emplace_back("UNDERWATER_MASK");
		for (std::size_t index = 0; index < kVRRenderScaleDisplaySizedTargets.size(); ++index) {
			const std::size_t probeIndex = kVRRenderScaleDisplayProbeIndex + index;
			if ((a_mask & (1ull << probeIndex)) != 0)
				names.emplace_back(magic_enum::enum_name(kVRRenderScaleDisplaySizedTargets[index]));
		}
		return names;
	}

	std::vector<std::string> GetVRRenderScaleStableEvidenceBlockerNames(uint64_t a_mask)
	{
		std::vector<std::string> names;
		auto add = [&](VRRenderScaleStableEvidenceBlocker a_blocker, const char* a_name) {
			if ((a_mask & ToMask(a_blocker)) != 0)
				names.emplace_back(a_name);
		};
		add(VRRenderScaleStableEvidenceBlocker::VendorDimensionsChanged, "vendor_dimensions_changed");
		add(VRRenderScaleStableEvidenceBlocker::BootGenerationMissing, "boot_generation_missing");
		add(VRRenderScaleStableEvidenceBlocker::StableProfileInvalid, "stable_profile_invalid");
		add(VRRenderScaleStableEvidenceBlocker::StableProfileInactive, "stable_profile_inactive");
		add(VRRenderScaleStableEvidenceBlocker::ProfileGenerationMismatch, "profile_generation_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::ProfileMethodMismatch, "profile_method_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::ProfileDimensionsMismatch, "profile_dimensions_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::FidelityInactive, "fidelity_inactive");
		add(VRRenderScaleStableEvidenceBlocker::BothEyesInvalid, "both_eyes_invalid");
		add(VRRenderScaleStableEvidenceBlocker::FidelityEpochMismatch, "fidelity_epoch_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::FidelityGenerationMismatch, "fidelity_generation_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::FidelityMethodMismatch, "fidelity_method_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::FidelityDimensionsMismatch, "fidelity_dimensions_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::FidelityMismatchRecorded, "fidelity_mismatch_recorded");
		add(VRRenderScaleStableEvidenceBlocker::FidelityEyesMismatch, "fidelity_eyes_mismatch");
		add(VRRenderScaleStableEvidenceBlocker::RetirementPending, "retirement_pending");
		add(VRRenderScaleStableEvidenceBlocker::RetirementFencePending, "retirement_fence_pending");
		add(VRRenderScaleStableEvidenceBlocker::RetirementCapacityBlocked, "retirement_capacity_blocked");
		add(VRRenderScaleStableEvidenceBlocker::PostLoadRecoveryActive, "post_load_recovery_active");
		add(VRRenderScaleStableEvidenceBlocker::StateScreenDimensionsMismatch, "state_screen_dimensions_mismatch");
		return names;
	}

	bool IsSubmittedVRPresentationTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		return std::find(
				   kSubmittedVRPresentationTargets.begin(),
				   kSubmittedVRPresentationTargets.end(),
				   a_target) != kSubmittedVRPresentationTargets.end();
	}

	bool IsVRNativeLayoutSubmitProtectedTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		return std::find(
				   kVRNativeLayoutSubmitProtectedTargets.begin(),
				   kVRNativeLayoutSubmitProtectedTargets.end(),
				   a_target) != kVRNativeLayoutSubmitProtectedTargets.end();
	}

	bool IsVRRenderScaleDisplaySizedTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		return std::find(
				   kVRRenderScaleDisplaySizedTargets.begin(),
				   kVRRenderScaleDisplaySizedTargets.end(),
				   a_target) != kVRRenderScaleDisplaySizedTargets.end();
	}

	bool IsVRRenderScaleEngineSizedTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		return std::find(
				   kVRRenderScaleEngineSizedTargets.begin(),
				   kVRRenderScaleEngineSizedTargets.end(),
				   a_target) != kVRRenderScaleEngineSizedTargets.end();
	}

	bool IsVRRenderScaleAlwaysResidentEngineTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		switch (a_target) {
		case RE::RENDER_TARGETS::kMAIN:
		case RE::RENDER_TARGETS::kMAIN_COPY:
		case RE::RENDER_TARGETS::kMOTION_VECTOR:
			return true;
		default:
			return false;
		}
	}

	bool IsVRPresentationRenderTargetTexture(ID3D11Texture2D* a_texture)
	{
		auto renderer = globals::game::renderer;
		if (!a_texture || !renderer)
			return false;

		const auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		for (const auto target : kSubmittedVRPresentationTargets) {
			if (REX::W32::AsReal(renderTargets[target].texture) == a_texture)
				return true;
		}

		return false;
	}

	bool IsVRNativeLayoutSubmitProtectedRenderTargetTexture(ID3D11Texture2D* a_texture)
	{
		return IsRenderTargetTextureInTargets(a_texture, kVRNativeLayoutSubmitProtectedTargets);
	}

	bool IsVRNativeEngineOutputSubmitTexture(ID3D11Texture2D* a_texture)
	{
		auto* renderer = globals::game::renderer;
		if (!a_texture || !renderer)
			return false;

		const auto sourceIdentity = GetCOMIdentityAddress(a_texture);
		const auto& mainTarget =
			renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
		if (mainTarget.texture &&
			GetCOMIdentityAddress(REX::W32::AsReal(mainTarget.texture)) == sourceIdentity) {
			return true;
		}

		const auto& vrFramebuffer =
			renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kVR_FRAMEBUFFER];
		if (vrFramebuffer.texture &&
			GetCOMIdentityAddress(REX::W32::AsReal(vrFramebuffer.texture)) == sourceIdentity) {
			return true;
		}

		return false;
	}

	bool IsVRFixedVendorOutputSubmitTexture(
		const Upscaling& a_upscaling,
		ID3D11Texture2D* a_texture)
	{
		if (IsVRNativeEngineOutputSubmitTexture(a_texture))
			return true;
		if (!a_texture)
			return false;

		const auto sourceIdentity = GetCOMIdentityAddress(a_texture);
		return a_upscaling.sharpenerTexture &&
		       a_upscaling.sharpenerTexture->resource &&
		       GetCOMIdentityAddress(a_upscaling.sharpenerTexture->resource.get()) ==
		           sourceIdentity;
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	Upscaling::VRRenderScaleBackendKind GetVRRenderScaleBackendFromFSRDispatchPath(
		FidelityFX::RuntimeUpscalerFramePath a_path)
	{
		switch (a_path) {
		case FidelityFX::RuntimeUpscalerFramePath::kHostFsr31:
		case FidelityFX::RuntimeUpscalerFramePath::kHostFsr31Fallback:
			return Upscaling::VRRenderScaleBackendKind::FSRHost;
		case FidelityFX::RuntimeUpscalerFramePath::kRuntimeFsr31:
			return Upscaling::VRRenderScaleBackendKind::FSRRuntime;
		case FidelityFX::RuntimeUpscalerFramePath::kRuntimeFsr4:
			return Upscaling::VRRenderScaleBackendKind::FSR4Runtime;
		case FidelityFX::RuntimeUpscalerFramePath::kInactive:
		default:
			return Upscaling::VRRenderScaleBackendKind::None;
		}
	}
#endif

	uint32_t ClampPositiveDimension(float a_dimension)
	{
		if (!std::isfinite(a_dimension))
			return 1u;

		return std::max<uint32_t>(1u, static_cast<uint32_t>(std::floor(std::max(a_dimension, 1.0f))));
	}

	bool RenderTargetTextureSizeMatches(ID3D11Texture2D* a_texture, uint32_t a_width, uint32_t a_height)
	{
		if (!a_texture)
			return false;

		D3D11_TEXTURE2D_DESC desc{};
		a_texture->GetDesc(&desc);
		return desc.Width == a_width && desc.Height == a_height;
	}

	struct RenderTargetSizeCheckOptions
	{
		bool allowMissing = false;
		bool requireCopy = false;
		bool requireUAV = false;
		bool requireViews = true;
	};

	bool RenderTargetDataSizeMatches(
		const RE::BSGraphics::RenderTargetData& a_renderTarget,
		uint32_t a_width,
		uint32_t a_height,
		RenderTargetSizeCheckOptions a_options)
	{
		if (!a_renderTarget.texture)
			return a_options.allowMissing;

		if (!RenderTargetTextureSizeMatches(REX::W32::AsReal(a_renderTarget.texture), a_width, a_height)) {
			return false;
		}

		if (a_options.requireViews && (!a_renderTarget.RTV || !a_renderTarget.SRV))
			return false;

		if (a_options.requireViews && a_options.requireUAV && !a_renderTarget.UAV)
			return false;

		if (a_options.requireCopy && !a_renderTarget.textureCopy)
			return false;

		if (a_renderTarget.textureCopy) {
			if (!RenderTargetTextureSizeMatches(REX::W32::AsReal(a_renderTarget.textureCopy), a_width, a_height) ||
				(a_options.requireViews && !a_renderTarget.SRVCopy)) {
				return false;
			}
		}

		return true;
	}

	bool RequiredRenderTargetTextureSizeMatches(
		RE::RENDER_TARGETS::RENDER_TARGET a_target,
		uint32_t a_width,
		uint32_t a_height,
		bool a_requireViews = true)
	{
		auto renderer = globals::game::renderer;
		if (!renderer)
			return false;

		const auto& renderTarget = renderer->GetRuntimeData().renderTargets[a_target];
		const bool requiresCopy =
			a_target == RE::RENDER_TARGETS::kREFRACTION_NORMALS ||
			a_target == RE::RENDER_TARGETS::kUNDERWATER_MASK;
		const bool requiresUAV = a_target == RE::RENDER_TARGETS::kMAIN;
		return RenderTargetDataSizeMatches(
			renderTarget,
			a_width,
			a_height,
			{ .requireCopy = requiresCopy, .requireUAV = requiresUAV, .requireViews = a_requireViews });
	}

	bool ExistingRenderTargetTextureSizeMatches(
		RE::RENDER_TARGETS::RENDER_TARGET a_target,
		uint32_t a_width,
		uint32_t a_height,
		bool a_requireViews = true)
	{
		auto renderer = globals::game::renderer;
		if (!renderer)
			return false;

		const auto& renderTarget = renderer->GetRuntimeData().renderTargets[a_target];
		return RenderTargetDataSizeMatches(
			renderTarget,
			a_width,
			a_height,
			{ .allowMissing = true, .requireViews = a_requireViews });
	}

	bool DepthStencilDataSizeMatches(
		const RE::BSGraphics::DepthStencilData& a_depthStencil,
		uint32_t a_width,
		uint32_t a_height,
		bool a_requireStencilSRV,
		bool a_requireViews = true)
	{
		if (!RenderTargetTextureSizeMatches(REX::W32::AsReal(a_depthStencil.texture), a_width, a_height)) {
			return false;
		}

		if (a_requireViews && (!a_depthStencil.views[0] || !a_depthStencil.depthSRV))
			return false;

		if (a_requireViews && a_requireStencilSRV && !a_depthStencil.stencilSRV)
			return false;

		return true;
	}

	bool RequiredDepthStencilTextureSizeMatches(
		RE::RENDER_TARGETS_DEPTHSTENCIL::RENDER_TARGET_DEPTHSTENCIL a_target,
		uint32_t a_width,
		uint32_t a_height,
		bool a_requireStencilSRV,
		bool a_requireViews = true)
	{
		auto renderer = globals::game::renderer;
		if (!renderer)
			return false;

		const auto& depthStencil = renderer->GetDepthStencilData().depthStencils[a_target];
		return DepthStencilDataSizeMatches(depthStencil, a_width, a_height, a_requireStencilSRV, a_requireViews);
	}

	bool AreVRRenderScaleRenderTargetsCompatibleForDimensions(
		float2 a_engineSize,
		float2 a_displaySize,
		bool a_requireViews)
	{
		if (!globals::game::isVR || !globals::game::renderer)
			return false;

		if (a_displaySize.x <= 0.0f || a_displaySize.y <= 0.0f)
			return false;

		if (a_engineSize.x <= 0.0f || a_engineSize.y <= 0.0f)
			return false;

		const uint32_t engineWidth = ClampPositiveDimension(a_engineSize.x);
		const uint32_t engineHeight = ClampPositiveDimension(a_engineSize.y);
		for (const auto target : kVRRenderScaleEngineSizedTargets) {
			const bool requireResidentTarget =
				a_requireViews || IsVRRenderScaleAlwaysResidentEngineTarget(target);
			const bool targetMatches =
				requireResidentTarget ?
					RequiredRenderTargetTextureSizeMatches(target, engineWidth, engineHeight, a_requireViews) :
					ExistingRenderTargetTextureSizeMatches(target, engineWidth, engineHeight, false);
			if (!targetMatches)
				return false;
		}

		if (!RequiredDepthStencilTextureSizeMatches(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN, engineWidth, engineHeight, false, a_requireViews) ||
			!RequiredDepthStencilTextureSizeMatches(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY, engineWidth, engineHeight, true, a_requireViews)) {
			return false;
		}

		const uint32_t underwaterWidth = ClampPositiveDimension(a_engineSize.x * 0.5f);
		const bool underwaterMatches =
			a_requireViews ?
				RequiredRenderTargetTextureSizeMatches(
					RE::RENDER_TARGETS::kUNDERWATER_MASK,
					underwaterWidth,
					engineHeight,
					true) :
				ExistingRenderTargetTextureSizeMatches(
					RE::RENDER_TARGETS::kUNDERWATER_MASK,
					underwaterWidth,
					engineHeight,
					false);
		if (!underwaterMatches) {
			return false;
		}

		const uint32_t displayWidth = ClampPositiveDimension(a_displaySize.x);
		const uint32_t displayHeight = ClampPositiveDimension(a_displaySize.y);
		for (const auto target : kVRRenderScaleDisplaySizedTargets) {
			if (!ExistingRenderTargetTextureSizeMatches(target, displayWidth, displayHeight, a_requireViews))
				return false;
		}

		return true;
	}

	bool AreVRRenderScaleRenderTargetsSizedForDimensions(float2 a_engineSize, float2 a_displaySize)
	{
		return AreVRRenderScaleRenderTargetsCompatibleForDimensions(a_engineSize, a_displaySize, true);
	}

	bool DoVRRenderScaleRenderTargetDimensionsMatch(float2 a_engineSize, float2 a_displaySize)
	{
		return AreVRRenderScaleRenderTargetsCompatibleForDimensions(a_engineSize, a_displaySize, false);
	}

	VRRenderScaleRenderTargetDimensionProbe ProbeVRRenderScaleRenderTargetDimensions(
		float2 a_engineSize,
		float2 a_displaySize)
	{
		VRRenderScaleRenderTargetDimensionProbe probe{};
		auto renderer = globals::game::renderer;
		if (!globals::game::isVR || !renderer ||
			a_engineSize.x <= 0.0f || a_engineSize.y <= 0.0f ||
			a_displaySize.x <= 0.0f || a_displaySize.y <= 0.0f) {
			probe.requiredMissingMask = std::numeric_limits<uint64_t>::max();
			return probe;
		}

		auto probeTexture = [&](ID3D11Texture2D* a_texture, uint32_t a_width, uint32_t a_height, std::size_t a_index, bool a_required) {
			const uint64_t bit = 1ull << a_index;
			if (!a_texture) {
				probe.missingMask |= bit;
				if (a_required)
					probe.requiredMissingMask |= bit;
				return;
			}

			const bool dimensionsMatch =
				RenderTargetTextureSizeMatches(a_texture, a_width, a_height);
			if (!dimensionsMatch)
				probe.dimensionMismatchMask |= bit;
		};
		auto probeRenderTarget = [&](RE::RENDER_TARGETS::RENDER_TARGET a_target, uint32_t a_width, uint32_t a_height, std::size_t a_index, bool a_required) {
			const auto& renderTarget = renderer->GetRuntimeData().renderTargets[a_target];
			if (!renderTarget.texture) {
				probeTexture(nullptr, a_width, a_height, a_index, a_required);
				return;
			}
			probeTexture(REX::W32::AsReal(renderTarget.texture), a_width, a_height, a_index, a_required);
			if (renderTarget.textureCopy)
				probeTexture(REX::W32::AsReal(renderTarget.textureCopy), a_width, a_height, a_index, false);
		};

		const uint32_t engineWidth = ClampPositiveDimension(a_engineSize.x);
		const uint32_t engineHeight = ClampPositiveDimension(a_engineSize.y);
		for (std::size_t index = 0; index < kVRRenderScaleEngineSizedTargets.size(); ++index) {
			const auto target = kVRRenderScaleEngineSizedTargets[index];
			probeRenderTarget(
				target,
				engineWidth,
				engineHeight,
				index,
				IsVRRenderScaleAlwaysResidentEngineTarget(target));
		}
		probeRenderTarget(
			RE::RENDER_TARGETS::kVR_FRAMEBUFFER,
			engineWidth,
			engineHeight,
			kVRRenderScaleFramebufferProbeIndex,
			true);

		const auto& depthStencils = renderer->GetDepthStencilData().depthStencils;
		probeTexture(
			REX::W32::AsReal(depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture),
			engineWidth,
			engineHeight,
			kVRRenderScaleDepthMainProbeIndex,
			true);
		probeTexture(
			REX::W32::AsReal(depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY].texture),
			engineWidth,
			engineHeight,
			kVRRenderScaleDepthCopyProbeIndex,
			true);

		probeRenderTarget(
			RE::RENDER_TARGETS::kUNDERWATER_MASK,
			ClampPositiveDimension(a_engineSize.x * 0.5f),
			engineHeight,
			kVRRenderScaleUnderwaterProbeIndex,
			false);

		const uint32_t displayWidth = ClampPositiveDimension(a_displaySize.x);
		const uint32_t displayHeight = ClampPositiveDimension(a_displaySize.y);
		for (std::size_t index = 0; index < kVRRenderScaleDisplaySizedTargets.size(); ++index) {
			probeRenderTarget(
				kVRRenderScaleDisplaySizedTargets[index],
				displayWidth,
				displayHeight,
				kVRRenderScaleDisplayProbeIndex + index,
				false);
		}

		return probe;
	}

	std::optional<VRRenderScaleRenderTargetDimensionProbe> ProbeVRRenderScalePhysicalTargetProfileLocked(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize)
	{
		if (!a_state ||
			!std::isfinite(a_engineSize.x) || !std::isfinite(a_engineSize.y) ||
			!std::isfinite(a_displaySize.x) || !std::isfinite(a_displaySize.y) ||
			a_engineSize.x <= 0.0f || a_engineSize.y <= 0.0f ||
			a_displaySize.x <= 0.0f || a_displaySize.y <= 0.0f) {
			return std::nullopt;
		}

		if (ClampPositiveDimension(a_state->screenSize.x) != ClampPositiveDimension(a_engineSize.x) ||
			ClampPositiveDimension(a_state->screenSize.y) != ClampPositiveDimension(a_engineSize.y)) {
			return std::nullopt;
		}
		if (!a_state->HasCompleteRenderTargetResourcePublication(
				ClampPositiveDimension(a_engineSize.x),
				ClampPositiveDimension(a_engineSize.y))) {
			return std::nullopt;
		}

		const auto probe = ProbeVRRenderScaleRenderTargetDimensions(
			a_engineSize,
			a_displaySize);
		return probe;
	}

	bool IsVRRenderScalePhysicalTargetProfileReusableLocked(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize)
	{
		const auto probe = ProbeVRRenderScalePhysicalTargetProfileLocked(
			a_state,
			a_engineSize,
			a_displaySize);
		return probe && probe->MatchesReusableLayout();
	}

	bool IsVRRenderScalePhysicalTargetProfileReusable(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize)
	{
		const std::shared_lock recreateReadLock(
			Hooks::GetRenderTargetRecreationMutex());
		return IsVRRenderScalePhysicalTargetProfileReusableLocked(
			a_state,
			a_engineSize,
			a_displaySize);
	}

	bool IsVRRenderScalePhysicalTargetProfilePublishableLocked(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize)
	{
		const auto probe = ProbeVRRenderScalePhysicalTargetProfileLocked(
			a_state,
			a_engineSize,
			a_displaySize);
		return probe && probe->MatchesPublishableLayout();
	}

	bool IsVRRenderScalePhysicalTargetProfilePublishable(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize)
	{
		const std::shared_lock recreateReadLock(
			Hooks::GetRenderTargetRecreationMutex());
		return IsVRRenderScalePhysicalTargetProfilePublishableLocked(
			a_state,
			a_engineSize,
			a_displaySize);
	}
}

namespace UpscalingDetail
{
	enum class VRIntermediateCleanupFenceResult : uint8_t
	{
		Ready,
		Pending,
		Failed
	};

	struct VRRenderScaleOfferedResourceReachability
	{
		uint64_t offeredMask = 0;
		uint64_t poisonedMask = 0;
	};

	VRRenderScaleOfferedResourceReachability
	FindVRRenderScaleOfferedResourceReachability(
		const Upscaling::VRRenderScaleCommonTargetOffer& a_offer,
		const Upscaling& a_upscaling) noexcept
	{
		VRRenderScaleOfferedResourceReachability reachability{};
		auto* renderer = globals::game::renderer;
		if (!renderer)
			return reachability;

		auto markIdentity = [&](std::uintptr_t a_identity) {
			if (a_identity == 0)
				return;
			if (a_offer.Succeeded()) {
				for (uint32_t index = 0; index < a_offer.resourceCount; ++index) {
					if (a_offer.identities[index] == a_identity)
						reachability.offeredMask |= 1ull << index;
				}
			}
			for (uint32_t index = 0;
				index < a_upscaling.vrRenderScalePoisonedOfferedResourceCount;
				++index) {
				if (GetCOMIdentityAddress(
						a_upscaling.vrRenderScalePoisonedOfferedResources[index].get()) ==
					a_identity) {
					reachability.poisonedMask |= 1ull << index;
				}
			}
		};
		auto markObject = [&](IUnknown* a_object) {
			markIdentity(GetCOMIdentityAddress(a_object));
		};
		auto markView = [&](ID3D11View* a_view) {
			if (!a_view)
				return;
			winrt::com_ptr<ID3D11Resource> resource;
			a_view->GetResource(resource.put());
			markObject(resource.get());
		};

		constexpr uint32_t renderTargetCount =
			static_cast<uint32_t>(RE::RENDER_TARGETS::kVRTOTAL);
		auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		for (uint32_t index = 0; index < renderTargetCount; ++index) {
			const auto& target = renderTargets[index];
			markObject(REX::W32::AsReal(target.texture));
			markObject(REX::W32::AsReal(target.textureCopy));
			markView(REX::W32::AsReal(target.RTV));
			markView(REX::W32::AsReal(target.SRV));
			markView(REX::W32::AsReal(target.SRVCopy));
			markView(REX::W32::AsReal(target.UAV));
		}

		constexpr uint32_t depthStencilCount =
			static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kVRTOTAL);
		auto& depthStencils = renderer->GetDepthStencilData().depthStencils;
		for (uint32_t index = 0; index < depthStencilCount; ++index) {
			const auto& target = depthStencils[index];
			markObject(REX::W32::AsReal(target.texture));
			for (auto* view : target.views)
				markView(REX::W32::AsReal(view));
			for (auto* view : target.readOnlyViews)
				markView(REX::W32::AsReal(view));
			markView(REX::W32::AsReal(target.depthSRV));
			markView(REX::W32::AsReal(target.stencilSRV));
		}
		return reachability;
	}

	bool HasLiveVRRenderScalePoisonedOfferedResources(
		const Upscaling& a_upscaling) noexcept
	{
		if (a_upscaling.vrRenderScalePoisonedOfferedResourceCount == 0)
			return false;
		const Upscaling::VRRenderScaleCommonTargetOffer noNewOffer{};
		return FindVRRenderScaleOfferedResourceReachability(
				   noNewOffer,
				   a_upscaling)
		           .poisonedMask != 0;
	}

	VRRenderScaleCommonTargetReclaimResult
	ReclaimVRRenderScaleCommonTargetResources(
		const Upscaling::VRRenderScaleCommonTargetOffer& a_offer,
		uint64_t a_reclaimMask) noexcept
	{
		VRRenderScaleCommonTargetReclaimResult reclaim{};
		const uint64_t validOfferMask =
			a_offer.resourceCount >= 64u ?
				std::numeric_limits<uint64_t>::max() :
				((1ull << a_offer.resourceCount) - 1ull);
		a_reclaimMask &= validOfferMask;
		if (a_reclaimMask == 0)
			return reclaim;
		if (!a_offer.Succeeded()) {
			reclaim.result = E_FAIL;
			reclaim.unsafeMask = a_reclaimMask;
			return reclaim;
		}

		std::array<IDXGIResource*,
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
			rawResources{};
		std::array<uint32_t,
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
			indices{};
		for (uint32_t index = 0; index < a_offer.resourceCount; ++index) {
			if ((a_reclaimMask & (1ull << index)) == 0)
				continue;
			indices[reclaim.requestedCount] = index;
			rawResources[reclaim.requestedCount] =
				a_offer.resources[index].get();
			++reclaim.requestedCount;
		}

		if (a_offer.api ==
				Upscaling::VRRenderScaleCommonTargetOfferAPI::Device4 &&
			a_offer.device4) {
			std::array<DXGI_RECLAIM_RESOURCE_RESULTS,
				Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
				results{};
			reclaim.result = a_offer.device4->ReclaimResources1(
				reclaim.requestedCount,
				rawResources.data(),
				results.data());
			if (FAILED(reclaim.result)) {
				reclaim.unsafeMask = a_reclaimMask;
				return reclaim;
			}
			for (uint32_t resultIndex = 0;
				resultIndex < reclaim.requestedCount;
				++resultIndex) {
				if (results[resultIndex] ==
					DXGI_RECLAIM_RESOURCE_RESULT_OK) {
					continue;
				}
				reclaim.unsafeMask |= 1ull << indices[resultIndex];
				if (results[resultIndex] ==
					DXGI_RECLAIM_RESOURCE_RESULT_NOT_COMMITTED) {
					++reclaim.notCommittedCount;
				} else {
					++reclaim.discardedCount;
				}
			}
			return reclaim;
		}

		if (a_offer.api ==
				Upscaling::VRRenderScaleCommonTargetOfferAPI::Device2 &&
			a_offer.device2) {
			std::array<BOOL,
				Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
				discarded{};
			reclaim.result = a_offer.device2->ReclaimResources(
				reclaim.requestedCount,
				rawResources.data(),
				discarded.data());
			if (FAILED(reclaim.result)) {
				reclaim.unsafeMask = a_reclaimMask;
				return reclaim;
			}
			for (uint32_t resultIndex = 0;
				resultIndex < reclaim.requestedCount;
				++resultIndex) {
				if (!discarded[resultIndex])
					continue;
				reclaim.unsafeMask |= 1ull << indices[resultIndex];
				++reclaim.discardedCount;
			}
			return reclaim;
		}

		reclaim.result = E_NOINTERFACE;
		reclaim.unsafeMask = a_reclaimMask;
		return reclaim;
	}

	bool AddVRRenderScalePoisonedOfferedResources(
		Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleCommonTargetOffer& a_offer,
		uint64_t a_unsafeMask) noexcept
	{
		std::array<winrt::com_ptr<IUnknown>,
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
			stagedResources{};
		std::array<std::uintptr_t,
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity>
			stagedIdentities{};
		uint32_t stagedCount = 0;
		for (uint32_t offerIndex = 0;
			offerIndex < a_offer.resourceCount;
			++offerIndex) {
			if ((a_unsafeMask & (1ull << offerIndex)) == 0)
				continue;
			const std::uintptr_t identity = a_offer.identities[offerIndex];
			bool alreadyTracked = false;
			for (uint32_t poisonIndex = 0;
				poisonIndex < a_upscaling.vrRenderScalePoisonedOfferedResourceCount;
				++poisonIndex) {
				if (GetCOMIdentityAddress(
						a_upscaling.vrRenderScalePoisonedOfferedResources[poisonIndex].get()) ==
					identity) {
					alreadyTracked = true;
					break;
				}
			}
			if (alreadyTracked)
				continue;
			bool alreadyStaged = false;
			for (uint32_t stagedIndex = 0;
				stagedIndex < stagedCount;
				++stagedIndex) {
				if (stagedIdentities[stagedIndex] == identity) {
					alreadyStaged = true;
					break;
				}
			}
			if (alreadyStaged)
				continue;
			if (a_upscaling.vrRenderScalePoisonedOfferedResourceCount >=
					Upscaling::kVRRenderScaleCommonTargetOfferCapacity ||
				stagedCount >=
					Upscaling::kVRRenderScaleCommonTargetOfferCapacity -
						a_upscaling.vrRenderScalePoisonedOfferedResourceCount) {
				return false;
			}

			if (!a_offer.resources[offerIndex] ||
				FAILED(a_offer.resources[offerIndex]->QueryInterface(
					stagedResources[stagedCount].put())) ||
				!stagedResources[stagedCount]) {
				return false;
			}
			stagedIdentities[stagedCount] = identity;
			++stagedCount;
		}

		// Commit only after capacity and every identity reference are proven. A
		// failed batch must never leave an unsafe resource partially tracked.
		for (uint32_t stagedIndex = 0;
			stagedIndex < stagedCount;
			++stagedIndex) {
			a_upscaling.vrRenderScalePoisonedOfferedResources[a_upscaling.vrRenderScalePoisonedOfferedResourceCount] =
				std::move(stagedResources[stagedIndex]);
			++a_upscaling.vrRenderScalePoisonedOfferedResourceCount;
		}
		return true;
	}

	void TransferVRRenderScalePoisonedOfferedResourcesToRetirement(
		Upscaling& a_upscaling,
		VREngineTargetGenerationDelta& a_delta) noexcept
	{
		for (uint32_t index = 0;
			index < a_upscaling.vrRenderScalePoisonedOfferedResourceCount;
			++index) {
			if (a_upscaling.vrRenderScalePoisonedOfferedResources[index]) {
				a_delta.resources.emplace_back(
					std::move(a_upscaling.vrRenderScalePoisonedOfferedResources[index]));
				if (a_delta.poisonReferenceCount !=
					std::numeric_limits<uint32_t>::max()) {
					++a_delta.poisonReferenceCount;
				}
			}
		}
		a_upscaling.vrRenderScalePoisonedOfferedResourceCount = 0;
	}

	static_assert(offsetof(RE::BSGraphics::RenderTargetData, texture) == 0x00);
	static_assert(offsetof(RE::BSGraphics::RenderTargetData, textureCopy) == 0x08);
	static_assert(offsetof(RE::BSGraphics::RenderTargetData, RTV) == 0x10);
	static_assert(offsetof(RE::BSGraphics::RenderTargetData, SRV) == 0x18);
	static_assert(offsetof(RE::BSGraphics::RenderTargetData, SRVCopy) == 0x20);
	static_assert(offsetof(RE::BSGraphics::RenderTargetData, UAV) == 0x28);
	static_assert(sizeof(RE::BSGraphics::RenderTargetData) == 0x30);

	static_assert(offsetof(RE::BSGraphics::DepthStencilData, texture) == 0x00);
	static_assert(offsetof(RE::BSGraphics::DepthStencilData, views) == 0x08);
	static_assert(offsetof(RE::BSGraphics::DepthStencilData, readOnlyViews) == 0x48);
	static_assert(offsetof(RE::BSGraphics::DepthStencilData, depthSRV) == 0x88);
	static_assert(offsetof(RE::BSGraphics::DepthStencilData, stencilSRV) == 0x90);
	static_assert(sizeof(RE::BSGraphics::DepthStencilData) == 0x98);

	bool IsVREngineTargetRetirementAvailable()
	{
		// Live VR 1.4.15 analysis established that the full native recreate
		// routine reaches Renderer::CreateRenderTarget/CreateDepthStencil
		// without releasing these table fields, and that the leaf creators pass
		// them directly to D3D11 Create* output parameters. Other runtimes remain
		// fail-closed until their complete ownership route is proven.
		return REL::Module::IsVR() &&
		       REL::Module::get().version() == SKSE::RUNTIME_VR_1_4_15;
	}

	void InvalidateVREngineTargetOwnershipProvenance(Upscaling& a_upscaling) noexcept
	{
		std::fill(
			a_upscaling.vrEngineTargetOwnedOutputProvenance.begin(),
			a_upscaling.vrEngineTargetOwnedOutputProvenance.end(),
			Upscaling::VREngineTargetSlotProvenance{});
		a_upscaling.vrEngineTargetProvenanceRenderer = nullptr;
		a_upscaling.vrEngineTargetProvenanceDevice = nullptr;
	}

	template <class T>
	void CaptureVREngineOutputSlot(
		VREngineTargetGenerationSnapshot& a_snapshot,
		T*& a_pointer,
		Upscaling::VREngineTargetSlotProvenance& a_provenance,
		uint32_t a_provenanceIndex)
	{
		VREngineOutputSlotSnapshot slot{};
		slot.address = std::addressof(a_pointer);
		slot.previous = a_pointer;
		slot.provenanceIndex = a_provenanceIndex;
		if (a_pointer &&
			a_provenance.address == slot.address &&
			a_provenance.pointer == a_pointer) {
			slot.provenReference = static_cast<IUnknown*>(REX::W32::AsReal(a_pointer));
			if (a_snapshot.provenPointerCount != std::numeric_limits<uint32_t>::max())
				++a_snapshot.provenPointerCount;
		} else {
			// Any external or CSX-side slot mutation invalidates provenance. A
			// matching value may only become releasable after it is observed as
			// the direct output of Skyrim's native target creator.
			a_provenance = {};
		}
		if (a_pointer) {
			const bool aliased = std::any_of(
				a_snapshot.slots.begin(),
				a_snapshot.slots.end(),
				[&](const auto& a_existing) { return a_existing.previous == slot.previous; });
			if (aliased) {
				if (a_snapshot.aliasedPointerCount != std::numeric_limits<uint32_t>::max())
					++a_snapshot.aliasedPointerCount;
			}
		}
		slot.read = [](void* a_address) noexcept -> void* {
			return *static_cast<T**>(a_address);
		};
		slot.write = [](void* a_address, void* a_value) noexcept {
			*static_cast<T**>(a_address) = static_cast<T*>(a_value);
		};
		if (a_pointer && a_snapshot.capturedPointerCount != std::numeric_limits<uint32_t>::max())
			++a_snapshot.capturedPointerCount;
		a_snapshot.slots.push_back(slot);
	}

	VREngineTargetGenerationSnapshot CaptureVREngineTargetGeneration(Upscaling& a_upscaling)
	{
		VREngineTargetGenerationSnapshot snapshot{};
		snapshot.supported = IsVREngineTargetRetirementAvailable();
		if (!snapshot.supported || !globals::game::renderer || !globals::d3d::device)
			return snapshot;

		constexpr uint32_t renderTargetCount =
			static_cast<uint32_t>(RE::RENDER_TARGETS::kVRTOTAL);
		constexpr uint32_t depthStencilCount =
			static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kVRTOTAL);
		constexpr size_t renderTargetPointerCount = static_cast<size_t>(renderTargetCount) * 6u;
		constexpr size_t depthStencilPointerCount = static_cast<size_t>(depthStencilCount) * 19u;
		constexpr size_t totalPointerCount = renderTargetPointerCount + depthStencilPointerCount;
		static_assert(totalPointerCount <= std::numeric_limits<uint32_t>::max());
		snapshot.slots.reserve(totalPointerCount);

		auto* renderer = globals::game::renderer;
		auto* device = globals::d3d::device;
		const bool provenanceIdentityChanged =
			a_upscaling.vrEngineTargetProvenanceRenderer != renderer ||
			a_upscaling.vrEngineTargetProvenanceDevice != device;
		if (a_upscaling.vrEngineTargetOwnedOutputProvenance.size() != totalPointerCount) {
			a_upscaling.vrEngineTargetOwnedOutputProvenance.assign(
				totalPointerCount,
				Upscaling::VREngineTargetSlotProvenance{});
		} else if (provenanceIdentityChanged) {
			InvalidateVREngineTargetOwnershipProvenance(a_upscaling);
		}
		a_upscaling.vrEngineTargetProvenanceRenderer = renderer;
		a_upscaling.vrEngineTargetProvenanceDevice = device;
		snapshot.renderer = renderer;
		snapshot.device = device;

		uint32_t provenanceIndex = 0;
		auto capture = [&](auto*& a_pointer) {
			auto& provenance =
				a_upscaling.vrEngineTargetOwnedOutputProvenance[provenanceIndex];
			CaptureVREngineOutputSlot(
				snapshot,
				a_pointer,
				provenance,
				provenanceIndex);
			++provenanceIndex;
		};
		auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		for (uint32_t index = 0; index < renderTargetCount; ++index) {
			auto& target = renderTargets[index];
			capture(target.texture);
			capture(target.textureCopy);
			capture(target.RTV);
			capture(target.SRV);
			capture(target.SRVCopy);
			capture(target.UAV);
		}

		auto& depthStencils = renderer->GetDepthStencilData().depthStencils;
		for (uint32_t index = 0; index < depthStencilCount; ++index) {
			auto& target = depthStencils[index];
			capture(target.texture);
			for (auto*& view : target.views)
				capture(view);
			for (auto*& view : target.readOnlyViews)
				capture(view);
			capture(target.depthSRV);
			capture(target.stencilSRV);
		}

		// Cubemap and Texture3D targets remain intentionally excluded. The
		// analysed render/depth creators establish no ownership contract for
		// those families, even when the parent recreate routine touches them.

		if (provenanceIndex != totalPointerCount) {
			InvalidateVREngineTargetOwnershipProvenance(a_upscaling);
			return snapshot;
		}
		snapshot.valid = true;
		return snapshot;
	}

	VREngineTargetGenerationDelta PrepareVREngineTargetGenerationDelta(
		const VREngineTargetGenerationSnapshot& a_snapshot)
	{
		VREngineTargetGenerationDelta delta{};
		delta.supported = a_snapshot.supported;
		delta.capturedPointerCount = a_snapshot.capturedPointerCount;
		delta.aliasedPointerCount = a_snapshot.aliasedPointerCount;
		delta.provenPointerCount = a_snapshot.provenPointerCount;
		// Each proven D3D output slot contributes one reference. Repeated COM
		// identities therefore require repeated releases rather than
		// pointer-identity deduplication.
		delta.resources.reserve(
			static_cast<std::size_t>(a_snapshot.provenPointerCount) +
			Upscaling::kVRRenderScaleCommonTargetOfferCapacity);
		return delta;
	}

	void NeutralizeReleasedDeferredTargetSnapshots(
		VREngineTargetGenerationSnapshot& a_snapshot,
		Upscaling& a_upscaling) noexcept
	{
		if (!a_snapshot.valid)
			return;
		constexpr std::array deferredTargets{
			static_cast<uint32_t>(ALBEDO),
			static_cast<uint32_t>(SPECULAR),
			static_cast<uint32_t>(REFLECTANCE),
			static_cast<uint32_t>(NORMALROUGHNESS),
			static_cast<uint32_t>(MASKS),
			static_cast<uint32_t>(MASKS2),
			static_cast<uint32_t>(RE::RENDER_TARGETS::kWATER_1),
			static_cast<uint32_t>(RE::RENDER_TARGETS::kWATER_2),
		};
		// Deferred::ReleaseRenderTargets releases exactly texture, RTV, SRV, and
		// UAV for these slots. Do not retain their raw pre-release pointers as a
		// rollback owner; the native creator may legitimately leave one null.
		constexpr std::array<uint32_t, 4> releasedOffsets{ 0u, 2u, 3u, 5u };
		for (const uint32_t targetIndex : deferredTargets) {
			for (const uint32_t offset : releasedOffsets) {
				const size_t slotIndex =
					static_cast<size_t>(targetIndex) * 6u + offset;
				if (slotIndex >= a_snapshot.slots.size())
					continue;
				auto& slot = a_snapshot.slots[slotIndex];
				slot.previous = nullptr;
				slot.provenReference = nullptr;
				if (slot.provenanceIndex <
					a_upscaling.vrEngineTargetOwnedOutputProvenance.size()) {
					a_upscaling.vrEngineTargetOwnedOutputProvenance[slot.provenanceIndex] = {};
				}
			}
		}

		a_snapshot.capturedPointerCount = 0;
		a_snapshot.aliasedPointerCount = 0;
		a_snapshot.provenPointerCount = 0;
		for (size_t index = 0; index < a_snapshot.slots.size(); ++index) {
			const auto& slot = a_snapshot.slots[index];
			if (slot.previous) {
				++a_snapshot.capturedPointerCount;
				for (size_t prior = 0; prior < index; ++prior) {
					if (a_snapshot.slots[prior].previous == slot.previous) {
						++a_snapshot.aliasedPointerCount;
						break;
					}
				}
			}
			if (slot.provenReference)
				++a_snapshot.provenPointerCount;
		}
	}

	bool ReconcileVREngineTargetGeneration(
		const VREngineTargetGenerationSnapshot& a_snapshot,
		VREngineTargetGenerationDelta& a_delta,
		Upscaling& a_upscaling) noexcept
	{
		if (!a_snapshot.valid ||
			a_snapshot.renderer != globals::game::renderer ||
			a_snapshot.device != globals::d3d::device ||
			a_upscaling.vrEngineTargetOwnedOutputProvenance.size() != a_snapshot.slots.size() ||
			!a_delta.resources.empty() ||
			a_delta.resources.capacity() < a_snapshot.provenPointerCount) {
			InvalidateVREngineTargetOwnershipProvenance(a_upscaling);
			a_delta.provenPointerCount = 0;
			return false;
		}

		for (size_t index = 0; index < a_snapshot.slots.size(); ++index) {
			const auto& slot = a_snapshot.slots[index];
			if (!slot.address ||
				!slot.read ||
				!slot.write ||
				slot.provenanceIndex != static_cast<uint32_t>(index)) {
				InvalidateVREngineTargetOwnershipProvenance(a_upscaling);
				a_delta.provenPointerCount = 0;
				return false;
			}
		}

		for (const auto& slot : a_snapshot.slots) {
			void* current = slot.read(slot.address);
			auto& provenance =
				a_upscaling.vrEngineTargetOwnedOutputProvenance[slot.provenanceIndex];
			if (current == slot.previous)
				continue;

			if (!current && slot.previous) {
				slot.write(slot.address, slot.previous);
				provenance.address = slot.address;
				provenance.pointer = slot.provenReference ? slot.previous : nullptr;
				if (a_delta.restoredPointerCount != std::numeric_limits<uint32_t>::max())
					++a_delta.restoredPointerCount;
				continue;
			}

			if (slot.previous) {
				if (slot.provenReference) {
					// Capacity was reserved before recreation, so transferring
					// this proven old reference cannot allocate here.
					a_delta.resources.emplace_back();
					a_delta.resources.back().attach(slot.provenReference);
					if (a_delta.replacedPointerCount != std::numeric_limits<uint32_t>::max())
						++a_delta.replacedPointerCount;
				} else if (a_delta.retainedUnprovenPointerCount != std::numeric_limits<uint32_t>::max()) {
					// Preserve vanilla leak behavior when the old pointer was not
					// observed as a native output for this exact slot.
					++a_delta.retainedUnprovenPointerCount;
				}
			}

			// No code runs between the native creator and this checkpoint.
			// A changed non-null value is therefore a proven native output for
			// this exact slot and may be reclaimed on a later replacement.
			provenance.address = slot.address;
			provenance.pointer = current;
		}
		return true;
	}

	void CaptureVREngineTargetGenerationPreparation(void* a_context)
	{
		auto* context =
			static_cast<VREngineTargetRecreateCheckpointContext*>(
				a_context);
		if (!context ||
			!context->upscaling ||
			!context->snapshot ||
			!context->delta) {
			return;
		}

		// The queue is owned by Apply and the target table by the Hook. Hold the
		// LoadingMenu edge and serial through native creation plus CSX setup so a
		// new menu generation cannot begin after admission but before mutation.
		context->loadingGateLock = std::unique_lock<std::mutex>(
			g_vrLoadingMenuGateReconciliationMutex);
		context->loadingSerialLock = std::unique_lock<std::mutex>(
			g_vrLoadingTransitionSerialMutex);
		context->loadingSerialReadOwner.emplace(context->loadingSerialLock);
		if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
			IsLoadingMenuContextActive()) {
			throw std::runtime_error(
				"LoadingMenu ownership changed before VR render-target recreation");
		}
		if (context->recoveryEpoch != 0) {
			const uint64_t currentLoadingSerial =
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
			std::scoped_lock controllerLock(
				context->upscaling->vrRenderScaleTransitionControllerMutex);
			const auto& recovery =
				context->upscaling->vrRenderScaleTransitionController.postLoadRecovery;
			if (!recovery.active ||
				recovery.recoveryEpoch != context->recoveryEpoch ||
				recovery.transitionEpoch != context->transitionEpoch ||
				recovery.loadingSerial != currentLoadingSerial) {
				throw std::runtime_error(
					"Post-load recovery ownership changed before VR render-target recreation");
			}
		}

		// Capture and reserve all bookkeeping before publishing the irreversible
		// boundary. A bookkeeping allocation failure must not create a false
		// post-mutation recovery chain.
		*context->snapshot =
			CaptureVREngineTargetGeneration(
				*context->upscaling);
		if (context->releaseDeferredTargetsForRelief) {
			NeutralizeReleasedDeferredTargetSnapshots(
				*context->snapshot,
				*context->upscaling);
		}
		*context->delta =
			PrepareVREngineTargetGenerationDelta(
				*context->snapshot);
		context->captured = true;
	}

	void MarkVREngineTargetGenerationMutationEntered(void* a_context)
	{
		auto* context =
			static_cast<VREngineTargetRecreateCheckpointContext*>(
				a_context);
		if (!context ||
			!context->captured ||
			!context->upscaling) {
			throw std::runtime_error(
				"VR render-scale creator entered without prepared ownership");
		}
		if (context->transitionEpoch == 0 ||
			!context->upscaling->MarkVRRenderScalePhysicalMutationUnresolved(
				context->transitionEpoch)) {
			throw std::runtime_error(
				"VR render-scale physical mutation ownership changed before recreation");
		}
		context->physicalBoundaryEntered = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
			context->transitionEpoch,
			VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
				EngineTargetCreator);
		context->upscaling->RecordVRRenderScalePreparationCreatorEntered(
			context->transitionEpoch);
#endif
		if (context->releaseDeferredTargetsForRelief && globals::deferred) {
			globals::deferred->ReleaseRenderTargets();
		}
		context->offer =
			context->upscaling->PrepareVRRenderScaleCommonTargetResidencyDrain(
				context->transitionEpoch,
				context->trimReason);
	}

	bool ReconcileVREngineTargetGenerationCheckpoint(
		void* a_context,
		bool a_reclaimAll) noexcept
	{
		auto* context = static_cast<VREngineTargetRecreateCheckpointContext*>(a_context);
		if (!context)
			return false;

		if (context->reached)
			return context->resourcesSafeForRecoverySetup;
		context->reached = true;
		if (!context->captured ||
			!context->upscaling ||
			!context->snapshot ||
			!context->delta) {
			return false;
		}
		context->reconciled = ReconcileVREngineTargetGeneration(
			*context->snapshot,
			*context->delta,
			*context->upscaling);
		const auto reachability =
			FindVRRenderScaleOfferedResourceReachability(
				context->offer,
				*context->upscaling);
		const uint64_t allOfferedMask =
			!context->offer.Succeeded() ?
				0u :
			context->offer.resourceCount >= 64u ?
				std::numeric_limits<uint64_t>::max() :
				((1ull << context->offer.resourceCount) - 1ull);
		context->reclaim = ReclaimVRRenderScaleCommonTargetResources(
			context->offer,
			context->reconciled && !a_reclaimAll ?
				reachability.offeredMask :
				allOfferedMask);
		const bool poisonTracked =
			context->reclaim.unsafeMask == 0 ||
			AddVRRenderScalePoisonedOfferedResources(
				*context->upscaling,
				context->offer,
				context->reclaim.unsafeMask);
		context->poisonTrackingFailed =
			context->reclaim.unsafeMask != 0 && !poisonTracked;
		context->resourcesSafeForRecoverySetup =
			!a_reclaimAll &&
			context->reconciled &&
			context->reclaim.Safe() &&
			poisonTracked &&
			reachability.poisonedMask == 0;
		context->generationComplete =
			context->resourcesSafeForRecoverySetup &&
			context->delta->restoredPointerCount == 0;
		if (context->resourcesSafeForRecoverySetup) {
			TransferVRRenderScalePoisonedOfferedResourcesToRetirement(
				*context->upscaling,
				*context->delta);
		}
		return context->resourcesSafeForRecoverySetup;
	}

	bool VRRenderScaleRelatchSignatureEquals(
		const Upscaling::VRRenderScaleRelatchSignature& a_lhs,
		const Upscaling::VRRenderScaleRelatchSignature& a_rhs)
	{
		return a_lhs.valid == a_rhs.valid &&
		       a_lhs.method == a_rhs.method &&
		       a_lhs.renderScaleActive == a_rhs.renderScaleActive &&
		       a_lhs.qualityMode == a_rhs.qualityMode &&
		       a_lhs.dlssPreset == a_rhs.dlssPreset &&
		       a_lhs.renderEyeWidth == a_rhs.renderEyeWidth &&
		       a_lhs.renderEyeHeight == a_rhs.renderEyeHeight &&
		       a_lhs.displayEyeWidth == a_rhs.displayEyeWidth &&
		       a_lhs.displayEyeHeight == a_rhs.displayEyeHeight;
	}

	void ClearVRRenderScaleRelatchSignature(Upscaling::VRRenderScaleRelatchSignature& a_signature)
	{
		a_signature = {};
	}

	VRIntermediateCleanupFenceResult BeginOrPollVRIntermediateCleanupFence(
		winrt::com_ptr<ID3D11Query>& a_query,
		const char* a_reason)
	{
		auto context = globals::d3d::context;
		auto device = globals::d3d::device;
		if (!context || !device) {
			a_query = nullptr;
			return VRIntermediateCleanupFenceResult::Ready;
		}

		if (a_query) {
			const HRESULT dataResult = context->GetData(a_query.get(), nullptr, 0, 0);
			if (dataResult == S_OK) {
				a_query = nullptr;
				return VRIntermediateCleanupFenceResult::Ready;
			}
			if (dataResult == S_FALSE)
				return VRIntermediateCleanupFenceResult::Pending;

			logger::debug("[VRRenderScale] D3D11 idle fence poll failed before {}: 0x{:08X}",
				a_reason && *a_reason ? a_reason : "VR intermediate cleanup",
				static_cast<uint32_t>(dataResult));
			a_query = nullptr;
			return VRIntermediateCleanupFenceResult::Failed;
		}

		D3D11_QUERY_DESC queryDesc{};
		queryDesc.Query = D3D11_QUERY_EVENT;
		winrt::com_ptr<ID3D11Query> query;
		const HRESULT createResult = device->CreateQuery(&queryDesc, query.put());
		if (FAILED(createResult)) {
			logger::debug("[VRRenderScale] D3D11 idle fence creation failed before {}: 0x{:08X}",
				a_reason && *a_reason ? a_reason : "VR intermediate cleanup",
				static_cast<uint32_t>(createResult));
			return VRIntermediateCleanupFenceResult::Failed;
		}

		context->End(query.get());
		a_query = std::move(query);
		return VRIntermediateCleanupFenceResult::Pending;
	}

	bool HasVRIntermediateRetirementTailElapsed(
		uint32_t a_retireFrame,
		uint32_t a_currentFrame) noexcept
	{
		return static_cast<int32_t>(a_currentFrame - a_retireFrame) >
		       static_cast<int32_t>(kVRRetiredIntermediateTextureTailFrames);
	}

}

Upscaling::VRLowPeakNativeRestoreProgress Upscaling::GetVRLowPeakNativeRestoreProgress() const
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	return vrLowPeakNativeRestoreProgress;
}

Upscaling::VRLowPeakNativeRestoreOperation Upscaling::GetVRLowPeakNativeRestoreOperation() const
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	return vrLowPeakNativeRestoreOperation;
}

void Upscaling::ArmVRNativeRestorePresentationGuard(uint64_t a_epoch)
{
	if (a_epoch == 0)
		return;

	const uint64_t previousGuardEpoch =
		vrNativeRestorePresentationGuardEpoch.exchange(
			a_epoch,
			std::memory_order_acq_rel);
	if (previousGuardEpoch != a_epoch)
		ClearVRNativeRestorePresentationWatchdog();
}

bool Upscaling::BeginVRLowPeakNativeRestoreProgress(
	uint64_t a_epoch,
	const VRLowPeakNativeRestoreOperation& a_operation)
{
	if (a_epoch == 0 || !a_operation.valid)
		return false;

	// Serialize progress publication and guard arming with request supersession.
	// A successor either observes and transfers the fully armed transaction, or
	// wins first and makes this stale owner fail closed before teardown begins.
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	if (!VRVendorRelatchPolicy::CanArmNativeRestoreGuard(
			a_epoch,
			controller.targetEpoch)) {
		return false;
	}

	bool beganNewTransaction = false;
	{
		std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
		const uint64_t previousOwner =
			vrLowPeakNativeRestoreProgress.ownerEpoch;
		if (!VRVendorRelatchPolicy::BeginNativeRestore(
				vrLowPeakNativeRestoreProgress,
				a_epoch)) {
			return false;
		}
		beganNewTransaction = previousOwner != a_epoch;
		if (beganNewTransaction)
			vrLowPeakNativeRestoreOperation = a_operation;
	}

	// Vendor teardown can make the reduced physical submit invalid before native
	// targets exist. Arm the existing compositor guard at transaction admission so
	// the OpenVR hook submits its real black keepalive instead of creating a
	// no-submit gap or exposing the reduced original.
	if (beganNewTransaction)
		ArmVRNativeRestorePresentationGuard(a_epoch);
	return true;
}

bool Upscaling::RecordVRLowPeakNativeRestoreRetirement(
	uint64_t a_epoch,
	uint64_t a_retirementSerial)
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	return VRVendorRelatchPolicy::RecordNativeRestoreRetirement(
		vrLowPeakNativeRestoreProgress,
		a_epoch,
		a_retirementSerial);
}

bool Upscaling::CompleteVRLowPeakNativeRestoreVendorTeardown(
	uint64_t a_epoch)
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	return VRVendorRelatchPolicy::CompleteNativeRestoreVendorTeardown(
		vrLowPeakNativeRestoreProgress,
		a_epoch);
}

bool Upscaling::MarkVRLowPeakNativeRestoreComplete(
	uint64_t a_epoch,
	uint64_t a_completedRetirementSerial)
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	return VRVendorRelatchPolicy::CompleteNativeRestoreRetirement(
		vrLowPeakNativeRestoreProgress,
		a_epoch,
		a_completedRetirementSerial);
}

bool Upscaling::TryResumeVRLowPeakNativeRestoreAfterProvenRetirement(
	uint64_t a_expectedEpoch)
{
	if (a_expectedEpoch == 0 || !globals::state)
		return false;

	VRLowPeakNativeRestoreProgress progress{};
	VRLowPeakNativeRestoreOperation operation{};
	const bool loadingMenuPhysicallyOpen =
		IsLoadingMenuPhysicallyOpen();

	uint32_t queuedFrame = 0;
	uint32_t currentFrame = 0;
	uint64_t expectedRetirementSerial = 0;
	uint64_t completedRetirementSerial = 0;
	{
		const std::scoped_lock admissionLock(
			perfModeRenderTargetRecreateQueueMutex,
			g_vrLoadingTransitionSerialMutex,
			g_vrLoadingMenuGateReconciliationMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const bool loadingSerialOpen =
			g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
		const bool loadingMenuOpen =
			loadingMenuPhysicallyOpen ||
			IsLoadingMenuContextActive() ||
			loadingSerialOpen;
		{
			std::scoped_lock progressLock(
				vrLowPeakNativeRestoreProgressMutex);
			progress = vrLowPeakNativeRestoreProgress;
			operation = vrLowPeakNativeRestoreOperation;
		}
		const auto controller = GetVRRenderScaleTransitionSnapshot();
		uint64_t expectedLoadingSerial = 0;
		bool conflictingLoadingSerial = false;
		const auto inspectLoadingSerial = [&](const VRRenderScaleProfileSnapshot& a_profile) {
			if (!a_profile.valid ||
				a_profile.transitionEpoch != a_expectedEpoch ||
				a_profile.stabilizerDoorHandoffSerial == 0) {
				return;
			}
			if (expectedLoadingSerial != 0 &&
				expectedLoadingSerial != a_profile.stabilizerDoorHandoffSerial) {
				conflictingLoadingSerial = true;
				return;
			}
			expectedLoadingSerial = a_profile.stabilizerDoorHandoffSerial;
		};
		inspectLoadingSerial(controller.requested);
		inspectLoadingSerial(controller.applying);
		inspectLoadingSerial(controller.applied);
		const bool loadingSerialMatches =
			!conflictingLoadingSerial &&
			(expectedLoadingSerial == 0 ||
				expectedLoadingSerial == currentLoadingSerial);

		queuedFrame = pendingPerfModeRenderTargetRecreateFrame.load(
			std::memory_order_acquire);
		currentFrame = std::max(globals::state->frameCount, 1u);
		expectedRetirementSerial = progress.retirementSerial;
		completedRetirementSerial =
			vrIntermediateRetirementCompletedSerial.load(
				std::memory_order_acquire);
		if (!VRVendorRelatchPolicy::CanResumeNativeRestoreAfterProvenRetirement({
				.relatchPending = pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire),
				.queuedEpoch = pendingPerfModeRenderTargetRecreateEpoch.load(
					std::memory_order_acquire),
				.controllerTargetEpoch = controller.targetEpoch,
				.progress = progress,
				.operation = operation,
				.completedRetirementSerial = completedRetirementSerial,
				.queuedFrame = queuedFrame,
				.currentFrame = currentFrame,
				.queuedDelayFrames =
					pendingPerfModeRenderTargetRecreateDelayFrames.load(
						std::memory_order_acquire),
				.ordinaryRetryFrames =
					kVRUpscalingTransitionApplyDelayFrames,
				.queuedNativeRestoreRetirementSerial =
					pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.load(
						std::memory_order_acquire),
				.loadingMenuOpen = loadingMenuOpen,
				.loadingSerialMatches = loadingSerialMatches,
			})) {
			return false;
		}

		// Leave the immutable queue tuple intact. Removing only the elapsed-frame
		// wait lets the normal consumer run every remaining safety gate below.
		pendingPerfModeRenderTargetRecreateFrame.store(
			0,
			std::memory_order_release);
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Diag] Resuming native restore after proven retirement fence completion. epoch={} expectedSerial={} completedSerial={} queuedFrame={} frame={}",
			a_expectedEpoch,
			expectedRetirementSerial,
			completedRetirementSerial,
			queuedFrame,
			currentFrame);
	}
	return true;
}

bool Upscaling::AbortVRLowPeakNativeRestoreProgress(
	uint64_t a_expectedOwnerEpoch,
	uint64_t a_expectedGuardEpoch)
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	bool aborted = false;
	{
		std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
		aborted = VRVendorRelatchPolicy::AbortNativeRestore(
			vrLowPeakNativeRestoreProgress,
			a_expectedOwnerEpoch);
		if (aborted)
			vrLowPeakNativeRestoreOperation = {};
	}

	bool guardCleared = false;
	if (aborted) {
		guardCleared =
			vrNativeRestorePresentationGuardEpoch.exchange(
				0,
				std::memory_order_acq_rel) != 0;
	} else if (a_expectedGuardEpoch != 0) {
		guardCleared =
			vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
				a_expectedGuardEpoch,
				0,
				std::memory_order_acq_rel,
				std::memory_order_acquire);
	}
	if (guardCleared)
		ClearVRNativeRestorePresentationWatchdog();
	return aborted || guardCleared;
}

void Upscaling::ClearOwnedVRLowPeakNativeRestoreProgress(uint64_t a_expectedEpoch)
{
	if (a_expectedEpoch == 0)
		return;

	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	if (vrLowPeakNativeRestoreProgress.ownerEpoch != a_expectedEpoch)
		return;

	vrLowPeakNativeRestoreProgress = {};
	vrLowPeakNativeRestoreOperation = {};
}

void Upscaling::ClearAllVRLowPeakNativeRestoreProgress()
{
	std::scoped_lock lock(vrLowPeakNativeRestoreProgressMutex);
	vrLowPeakNativeRestoreProgress = {};
	vrLowPeakNativeRestoreOperation = {};
	vrLowPeakNativeRestoreCleanupActive.store(false, std::memory_order_release);
}

void Upscaling::DestroyVRIntermediateTextures(bool a_clearRapidTransitionGuard)
{
	foveatedBorrowedInputs = {};
	InvalidateFrameScopedUpscalingState();
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	RetiredVRIntermediateTextures retired{};
	retired.retireFrame = globals::state ? globals::state->frameCount : 0u;
	const auto transitionSnapshot = GetVRRenderScaleTransitionSnapshot();
	if (transitionSnapshot.relatchPlan.valid) {
		retired.transitionEpoch = transitionSnapshot.relatchPlan.transitionEpoch;
		retired.contractGeneration = transitionSnapshot.relatchPlan.contractGeneration;
	} else {
		retired.transitionEpoch = transitionSnapshot.applied.transitionEpoch;
		retired.contractGeneration = transitionSnapshot.applied.contractGeneration;
	}
	if (!CanAdmitVRIntermediateRetirement(retired.transitionEpoch))
		return;
	// Reserve before moving any owner. Allocation failure must leave the active
	// generation complete and reachable.
	retiredVRIntermediateTextures.reserve(
		kVRRetiredIntermediateTextureMaxSets);
	bool hasRetiredTextures = false;
	const auto retireArray = [&hasRetiredTextures](auto& a_source, auto& a_destination) {
		for (uint32_t i = 0; i < 2; ++i) {
			if (a_source[i])
				hasRetiredTextures = true;
			a_destination[i] = std::move(a_source[i]);
		}
	};

	retireArray(vrIntermediateColorIn, retired.colorIn);
	copyRawDepthRegionSourceSRV = nullptr;
	retireArray(vrIntermediateColorOut, retired.colorOut);
	retireArray(vrIntermediateDepth, retired.depth);
	retireArray(vrIntermediateLinearDepth, retired.linearDepth);
	retireArray(vrIntermediateMotionVectors, retired.motionVectors);
	retireArray(vrIntermediateReactiveMask, retired.reactiveMask);
	retireArray(vrIntermediateTransparencyMask, retired.transparencyMask);
	retireArray(submitStageDLSSSharpenerTexture, retired.submitStageDLSSSharpener);

	if (hasRetiredTextures) {
		retired.retirementSerial =
			vrIntermediateRetirementNextSerial.fetch_add(1, std::memory_order_acq_rel);
		vrIntermediateRetirementLastIssuedSerial.store(
			retired.retirementSerial,
			std::memory_order_release);
		retiredVRIntermediateTextures.push_back(std::move(retired));
		ScheduleVRIntermediateTextureCleanup();
		ServiceVRIntermediateTextureCleanup();
		UpdateVRIntermediateRetirementSnapshot(
			retiredVRIntermediateTextures.size() >= kVRRetiredIntermediateTextureMaxSets);
	}

	for (uint32_t i = 0; i < 2; ++i) {
		vrIntermediateColorIn[i].reset();
		vrIntermediateColorOut[i].reset();
		vrIntermediateDepth[i].reset();
		vrIntermediateLinearDepth[i].reset();
		vrIntermediateMotionVectors[i].reset();
		vrIntermediateReactiveMask[i].reset();
		vrIntermediateTransparencyMask[i].reset();
	}
	vrIntermediateTextureGeneration = 0;
	peripheryTAAHistoryReadIndex = 0;
	peripheryTAAHistory.Reset();

	submitStagePreparedFrame = std::numeric_limits<uint32_t>::max();
	submitStagePreparedGeneration = 0;
	submitStagePreparedFramePresentationOnly = false;
	submitStagePreparedFrameFoveatedRegionEncode = false;
	submitStagePreparedEyeMask = 0;
	submitStagePreparedInputProof = {};
	submitStageCurrentEyePreparedInputs = {};
	submitStageCurrentEyeSourceOwners = {};
	submitStagePreparedColorSourceOwner = nullptr;
	submitStagePreparedDepthSourceOwner = nullptr;
	submitStagePreparedMotionVectorSourceOwner = nullptr;
	submitStageVendorAdmissionCycle = 0;
	submitStageVendorAdmissionGeneration = 0;
	submitStageVendorAdmissionMethod = static_cast<uint32_t>(UpscaleMethod::kNONE);
	submitStageVendorAdmissionPresentationOnly = true;
	submitStageVendorAdmissionExactProviderReady = false;
	submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
	submitStageVendorAdmissionDLSSQualityMode = 0;
	submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
	submitStageVendorAdmissionFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorAdmissionEyeMask = 0;
	submitStageHotPresentationContract = {};
	submitStageVendorOutputFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputGeneration = 0;
	submitStageVendorOutputCompositorCycle = 0;
	submitStageVendorOutputPairProducerToken = 0;
	submitStageVendorOutputSourceWorldFrame =
		std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputSourceTexture = nullptr;
	submitStageVendorOutputSourceOwner = nullptr;
	submitStageVendorEyeState = {};
	submitStageFoveatedCenterState = {};
	submitStageRuntimeFSRStereoState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	submitStageForceFullEyeVendorFallback = false;
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	if (a_clearRapidTransitionGuard)
		ClearVRDLSSRapidTransitionGuard();
	submitStageMirrorFrame = std::numeric_limits<uint32_t>::max();
	submitStageMirrorEyeReady = {};
	submitStageMirrorSourceTexture = nullptr;
	submitStageFoveatedPeripheryTAAFrame = std::numeric_limits<uint32_t>::max();
	submitStageFoveatedPeripheryTAAEyeReady = {};
}

void Upscaling::ScheduleVRIntermediateTextureCleanup()
{
	if (retiredVRIntermediateTextures.empty()) {
		deferredVRIntermediateTextureCleanupFrame = 0;
		return;
	}

	if (vrIntermediateTextureCleanupFence) {
		const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
		deferredVRIntermediateTextureCleanupFrame = currentFrame + 1u;
		if (deferredVRIntermediateTextureCleanupFrame == 0)
			deferredVRIntermediateTextureCleanupFrame = 1u;
		return;
	}

	deferredVRIntermediateTextureCleanupFrame =
		retiredVRIntermediateTextures.front().retireFrame +
		kVRRetiredIntermediateTextureTailFrames + 1u;
	if (deferredVRIntermediateTextureCleanupFrame == 0)
		deferredVRIntermediateTextureCleanupFrame = 1u;
}

void Upscaling::ServiceVRIntermediateTextureCleanup(bool a_forceFence)
{
	if (retiredVRIntermediateTextures.empty()) {
		vrIntermediateTextureCleanupFence = nullptr;
		vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
		deferredVRIntermediateTextureCleanupFrame = 0;
		vrIntermediateRetirementCapacityLogged.store(false, std::memory_order_release);
		UpdateVRIntermediateRetirementSnapshot(false);
		return;
	}

	const bool reliefActive = IsVRRenderScaleMemoryReliefActive();
	const auto lowPeakProgress = GetVRLowPeakNativeRestoreProgress();
	const bool epochOwnedLowPeakRestoreActive =
		lowPeakProgress.phase ==
		VRVendorRelatchPolicy::NativeRestorePhase::SharedRetirementPending;
	const bool legacyLowPeakRestoreActive =
		vrLowPeakNativeRestoreCleanupActive.load(std::memory_order_acquire);
	const bool lowPeakNativeRestoreActive =
		epochOwnedLowPeakRestoreActive || legacyLowPeakRestoreActive;
	const bool forceFenceCleanup = a_forceFence || reliefActive || lowPeakNativeRestoreActive;
	const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
	const char* fenceReason =
		lowPeakNativeRestoreActive ?
			"VR full-resolution restore intermediate cleanup" :
			(forceFenceCleanup ? "VR intermediate retirement capacity" : "VR intermediate deferred cleanup");
	const auto publishPending = [&]() {
		ScheduleVRIntermediateTextureCleanup();
		UpdateVRIntermediateRetirementSnapshot(
			retiredVRIntermediateTextures.size() >= kVRRetiredIntermediateTextureMaxSets);
	};
	const auto completeRetirementsThrough = [&](uint64_t a_maxSerial) {
		if (a_maxSerial == 0)
			return uint64_t{ 0 };

		uint64_t completedSerial = 0;
		auto completedEnd = retiredVRIntermediateTextures.begin();
		while (completedEnd != retiredVRIntermediateTextures.end() &&
			   completedEnd->retirementSerial <= a_maxSerial) {
			completedSerial = completedEnd->retirementSerial;
			++completedEnd;
		}
		retiredVRIntermediateTextures.erase(
			retiredVRIntermediateTextures.begin(),
			completedEnd);
		return completedSerial;
	};
	const auto publishCompletedSerial = [&](uint64_t a_completedSerial) {
		if (a_completedSerial == 0)
			return;
		auto completedHighWater =
			vrIntermediateRetirementCompletedSerial.load(std::memory_order_acquire);
		while (completedHighWater < a_completedSerial &&
			   !vrIntermediateRetirementCompletedSerial.compare_exchange_weak(
				   completedHighWater,
				   a_completedSerial,
				   std::memory_order_acq_rel,
				   std::memory_order_acquire)) {
		}
	};

	if (vrIntermediateTextureCleanupFence) {
		const auto fenceResult = BeginOrPollVRIntermediateCleanupFence(
			vrIntermediateTextureCleanupFence,
			fenceReason);
		if (fenceResult != VRIntermediateCleanupFenceResult::Ready) {
			if (fenceResult == VRIntermediateCleanupFenceResult::Failed) {
				RecordVRRenderScaleCleanupFailure();
				vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
			}
			publishPending();
			return;
		}

		publishCompletedSerial(completeRetirementsThrough(
			vrIntermediateTextureCleanupFenceBatchMaxSerial));
		vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
	}

	if (!retiredVRIntermediateTextures.empty()) {
		// Pressure requests may accelerate polling, but never make an unelapsed
		// generation eligible for this fence batch.
		uint64_t eligibleMaxSerial = 0;
		if (globals::state) {
			for (const auto& retired : retiredVRIntermediateTextures) {
				if (!HasVRIntermediateRetirementTailElapsed(
						retired.retireFrame,
						currentFrame)) {
					break;
				}
				eligibleMaxSerial = retired.retirementSerial;
			}
		} else if (!globals::d3d::context || !globals::d3d::device) {
			eligibleMaxSerial =
				retiredVRIntermediateTextures.back().retirementSerial;
		}

		if (eligibleMaxSerial == 0) {
			publishPending();
			return;
		}

		const auto fenceResult = BeginOrPollVRIntermediateCleanupFence(
			vrIntermediateTextureCleanupFence,
			fenceReason);
		if (fenceResult == VRIntermediateCleanupFenceResult::Pending) {
			vrIntermediateTextureCleanupFenceBatchMaxSerial = eligibleMaxSerial;
			publishPending();
			return;
		}
		if (fenceResult == VRIntermediateCleanupFenceResult::Failed) {
			RecordVRRenderScaleCleanupFailure();
			vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
			publishPending();
			return;
		}

		publishCompletedSerial(
			completeRetirementsThrough(eligibleMaxSerial));
	}

	if (!retiredVRIntermediateTextures.empty()) {
		publishPending();
		return;
	}

	const uint64_t completedRetirementSerial =
		vrIntermediateRetirementCompletedSerial.load(
			std::memory_order_acquire);
	vrIntermediateTextureCleanupFence = nullptr;
	vrIntermediateTextureCleanupFenceBatchMaxSerial = 0;
	deferredVRIntermediateTextureCleanupFrame = 0;
	vrIntermediateRetirementCapacityLogged.store(false, std::memory_order_release);
	const bool completedEpochOwnedLowPeakRestore =
		epochOwnedLowPeakRestoreActive &&
		MarkVRLowPeakNativeRestoreComplete(
			lowPeakProgress.ownerEpoch,
			completedRetirementSerial);
	if (legacyLowPeakRestoreActive)
		vrLowPeakNativeRestoreCleanupActive.store(false, std::memory_order_release);
	if (completedEpochOwnedLowPeakRestore || legacyLowPeakRestoreActive) {
		logger::debug("[VRRenderScale] Cleared retired intermediates before full-resolution render-scale-off restore.");
	}
	if (reliefActive &&
		(vrRenderScaleMemoryReliefCleanEyeMask.load(std::memory_order_acquire) & kVRRenderScaleMemoryReliefCleanEyeMask) == kVRRenderScaleMemoryReliefCleanEyeMask) {
		ClearVRRenderScaleMemoryRelief();
		logger::debug("[VRRenderScale] Cleared memory relief after retired intermediate cleanup and clean full-eye evaluation.");
	}
	UpdateVRIntermediateRetirementSnapshot(false);
}

void Upscaling::UnbindUpscalingResources()
{
	auto context = globals::d3d::context;
	if (!context)
		return;

	context->OMSetRenderTargets(0, nullptr, nullptr);

	ID3D11ShaderResourceView* nullSRVs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {};
	context->VSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
	context->PSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
	context->GSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
	context->HSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
	context->DSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);
	context->CSSetShaderResources(0, ARRAYSIZE(nullSRVs), nullSRVs);

	ID3D11UnorderedAccessView* nullUAVs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
	context->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUAVs), nullUAVs, nullptr);

	ID3D11Buffer* nullCBs[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
	context->VSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);
	context->PSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);
	context->GSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);
	context->HSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);
	context->DSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);
	context->CSSetConstantBuffers(0, ARRAYSIZE(nullCBs), nullCBs);

	context->CSSetShader(nullptr, nullptr, 0);
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType a_type, const VRRenderScaleOwnedReleaseReceipt& a_receipt, bool a_eligible, const char* a_reason)
{
	using namespace VRRenderScaleRetryTelemetry;
	Event event{};
	event.type = a_type;
	event.reason = a_reason;
	event.context = a_receipt.drain.context;
	event.generation = a_receipt.drain.targetGeneration;
	event.beginFrame = a_receipt.drain.beginFrame;
	auto& proof = event.ownedRelease;
	proof.observed = true;
	proof.sourceGeneration = a_receipt.drain.sourceGeneration;
	proof.requiredProviders = (a_receipt.drain.needsFSR ? 1u : 0u) | (a_receipt.drain.needsDLSS ? 2u : 0u);
	proof.fsrRevision = a_receipt.drain.fsrRevision;
	proof.dlssRevision = a_receipt.drain.dlssRevision;
	proof.fsrTicketSerial = a_receipt.drain.fsrTicket;
	proof.dlssTicketSerial = a_receipt.drain.dlssTicket;
	proof.targetFSRRevision = a_receipt.targetFSRRevision;
	proof.targetDLSSRevision = a_receipt.targetDLSSRevision;
	proof.deviceIdentity = reinterpret_cast<uintptr_t>(a_receipt.drain.device.get());
	proof.contextIdentity = reinterpret_cast<uintptr_t>(a_receipt.drain.contextOwner.get());
	proof.queueIdentity = reinterpret_cast<uintptr_t>(a_receipt.drain.runtimeQueue.get());
	proof.targetQueueIdentity = reinterpret_cast<uintptr_t>(a_receipt.targetRuntimeQueue.get());
	proof.targetFenceIdentity = reinterpret_cast<uintptr_t>(a_receipt.targetRuntimeFence.get());
	proof.oldProofConsumed = a_receipt.consumed;
	proof.targetPublished = a_type != EventType::OwnedReleaseConsumed && a_receipt.targetPrepared;
	proof.providerPrepared = a_type == EventType::OwnedProviderPrepared;
	proof.eligible = a_eligible;
	// This observes blocking ownership obligations, not completion of cleanup-only fences.
	if (a_type == EventType::OwnedReleaseEligibility && a_eligible)
		proof.blockingCleanupReadyQpc = QueryVRRenderScalePresentationQpc();
	proof.requiredObligations = OldProviderDrained | ProviderResetCompleted | DetachedRetirementOwned | PhysicalContractPublished;
	proof.satisfiedObligations = (a_receipt.consumed ? OldProviderDrained | ProviderResetCompleted : 0u) |
	                             (proof.targetPublished ? PhysicalContractPublished : 0u) |
	                             (a_eligible ? DetachedRetirementOwned : 0u) |
	                             (proof.providerPrepared ? TargetProviderPrepared : 0u);
	RecordVRRenderScaleRetryEvent(event);
}
#endif

void Upscaling::RecordVRRenderScaleCleanupFailure() noexcept
{
	auto serial = vrRenderScaleCleanupFailureSerial.load(std::memory_order_acquire);
	while (serial != std::numeric_limits<uint64_t>::max() &&
		   !vrRenderScaleCleanupFailureSerial.compare_exchange_weak(serial, serial + 1u, std::memory_order_acq_rel)) {}
}

VRRelatchReleasePolicy::RetryHistory Upscaling::GetOwnedReleaseRetryHistory(const VRRenderScaleTransitionMetrics& a_metrics)
{
	return {
		.valid = a_metrics.valid && !a_metrics.superseded,
		.epoch = a_metrics.transitionEpoch,
		.requestID = a_metrics.requestID,
		.retries = a_metrics.retries,
		.readinessDeferrals = a_metrics.readinessDeferrals,
		.backendDeferrals = a_metrics.backendDeferrals,
		.pressureDeferrals = a_metrics.pressureDeferrals,
		.retirementDeferrals = a_metrics.retirementDeferrals,
		.failures = a_metrics.failures,
	};
}

bool Upscaling::IsVRRenderScaleOwnedDrainConsumable() const
{
	const auto& drain = vrRenderScaleRelatchDrain;
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	return drain.epoch != 0 && drain.requestID != 0 && !drain.priorCleanupDebt &&
	       vrRenderScaleOwnedReleaseRejectedEpoch != drain.epoch &&
	       controller.targetEpoch == drain.epoch && controller.metrics.current.requestID == drain.requestID &&
	       perfMode.GetBootSnapshot().generation == drain.sourceGeneration &&
	       pendingVRRenderScaleContractGeneration.load(std::memory_order_acquire) == drain.targetGeneration &&
	       drain.device && drain.device.get() == globals::d3d::device &&
	       drain.contextOwner && drain.contextOwner.get() == globals::d3d::context &&
	       drain.runtimeQueue.get() == dx12SwapChain.commandQueue.get() &&
	       drain.runtimeFence.get() == fidelityFX.GetFSRRelatchRuntimeFence().get() &&
	       (drain.needsFSR || drain.needsDLSS) &&
	       (!drain.needsFSR || (fidelityFX.IsFSRRelatchDrainReady(drain.epoch) &&
								   fidelityFX.GetFSRRelatchDrainRevision() == drain.fsrRevision &&
								   fidelityFX.GetFSRRelatchDrainTicket(drain.epoch) == drain.fsrTicket &&
								   drain.fsrTicket != 0 && drain.fsrTicket != UINT64_MAX && drain.fsrRevision != UINT64_MAX)) &&
	       (!drain.needsDLSS || (streamline.IsDLSSRelatchDrainReady(drain.epoch) &&
									streamline.dlssRelatchDrainProof.ProviderRevision() == drain.dlssRevision &&
									streamline.dlssRelatchDrainProof.TicketSerial(drain.epoch) == drain.dlssTicket &&
									drain.dlssTicket != 0 && drain.dlssTicket != UINT64_MAX && drain.dlssRevision != UINT64_MAX)) &&
	       VRRelatchReleasePolicy::CanUseOwnedRetryRelease({
			   .beforeWait = drain.beforeWait,
			   .afterOwnedWait = drain.afterOwnedWait,
			   .current = GetOwnedReleaseRetryHistory(controller.metrics.current),
			   .immutableSettingsTransition = true,
		   });
}

bool Upscaling::CanUseVRRenderScaleOwnedRelease(const VRRenderScaleOwnedReleaseReceipt& a_receipt)
{
	const auto& drain = a_receipt.drain;
	if (!globals::game::isVR || !a_receipt.consumed || !a_receipt.targetPrepared ||
		drain.epoch == 0 || vrRenderScaleOwnedReleaseRejectedEpoch == drain.epoch ||
		!drain.device || drain.device.get() != globals::d3d::device ||
		!drain.contextOwner || drain.contextOwner.get() != globals::d3d::context ||
		a_receipt.targetRuntimeQueue.get() != dx12SwapChain.commandQueue.get() ||
		!fidelityFX.IsFSRRelatchReleaseIdentityCurrent(a_receipt.targetFSRRevision, a_receipt.targetRuntimeFence.get()) ||
		IsSubmitStageDeviceLost() || fidelityFX.IsHostFSRStateQuarantined() ||
		fidelityFX.IsRuntimeUpscalerFailureLatched() ||
		a_receipt.targetFSRRevision != fidelityFX.GetFSRRelatchDrainRevision() ||
		a_receipt.targetDLSSRevision != streamline.dlssRelatchDrainProof.ProviderRevision() ||
		a_receipt.targetFSRRevision == UINT64_MAX || a_receipt.targetDLSSRevision == UINT64_MAX)
		return false;
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const auto& metrics = controller.metrics.current;
	const auto& boot = perfMode.GetBootSnapshot();
	if (!boot.valid || boot.generation != drain.targetGeneration || boot.method != a_receipt.method ||
		boot.qualityMode != a_receipt.qualityMode || controller.targetEpoch != drain.epoch ||
		!controller.applied.valid || controller.applied.transitionEpoch != drain.epoch ||
		controller.applied.requestID != drain.requestID || controller.applied.contractGeneration != drain.targetGeneration ||
		metrics.requestID != drain.requestID || metrics.contractGeneration != drain.targetGeneration ||
		metrics.memoryTrimFailures != 0 || metrics.memoryPreRecreateDrainFailures != 0 ||
		controller.postLoadRecovery.active || postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		GetVRLowPeakNativeRestoreProgress().ownerEpoch != 0 ||
		!IsVRRenderScalePhysicalContractConverged(a_receipt.method, a_receipt.qualityMode) ||
		!VRRelatchReleasePolicy::CanUseOwnedRetryRelease({
			.beforeWait = drain.beforeWait,
			.afterOwnedWait = drain.afterOwnedWait,
			.current = GetOwnedReleaseRetryHistory(metrics),
			.immutableSettingsTransition = true,
		}))
		return false;
	if (a_receipt.publishedHistory.valid &&
		(metrics.retries != a_receipt.publishedHistory.retries || metrics.readinessDeferrals != a_receipt.publishedHistory.readinessDeferrals))
		return false;
	if (a_receipt.method == UpscaleMethod::kFSR &&
		!fidelityFX.AreFSRProviderContextsCompatible(a_receipt.inputWidth, a_receipt.inputHeight,
			a_receipt.outputWidth, a_receipt.outputHeight, 2u, a_receipt.fsr4RuntimeEnable))
		return false;
	const auto mutation = GetVRRenderScalePhysicalMutationSnapshot();
	const auto completedSerial = vrIntermediateRetirementCompletedSerial.load(std::memory_order_acquire);
	std::array<VRRelatchReleasePolicy::IntermediateRetirementRecord, kVRRetiredIntermediateTextureMaxSets> pending{};
	uint32_t pendingCount = 0;
	if (a_receipt.intermediateCount > a_receipt.intermediates.size())
		return false;
	for (uint32_t index = 0; index < a_receipt.intermediateCount; ++index) {
		if (a_receipt.intermediates[index].serial > completedSerial)
			pending[pendingCount++] = a_receipt.intermediates[index];
	}
	const auto& retirement = controller.retirement;
	const auto& currentEngine = controller.engineTargetRetirement;
	if (retirement.pendingSets != pendingCount + currentEngine.pendingGenerations ||
		(retirement.pendingSets != 0 && (retirement.oldestEpoch != drain.epoch || retirement.newestEpoch != drain.epoch)))
		return false;
	auto engine = a_receipt.engine;
	engine.pending = currentEngine.pending;
	engine.oldestEpoch = currentEngine.oldestEpoch;
	engine.newestEpoch = currentEngine.newestEpoch;
	engine.pendingGenerations = currentEngine.pendingGenerations;
	engine.pendingReleaseCount = currentEngine.pendingReleaseCount;
	engine.fenceFailures = currentEngine.fenceFailures;
	engine.admissionBlocked = currentEngine.capacityBlocked;
	if (engine.issuedReferenceCount != 0 &&
		(currentEngine.newestEpoch != drain.epoch ||
			(!currentEngine.pending && currentEngine.lastReleasedPointerCount != engine.issuedReferenceCount)))
		return false;
	const auto& trim = controller.memoryTrim;
	return VRRelatchReleasePolicy::AreReleaseObligationsSatisfied({
		.epoch = drain.epoch,
		.targetGeneration = drain.targetGeneration,
		.physicalMutationCompleted = mutation.epoch == 0 && (mutation.serializationEpoch == 0 || mutation.serializationEpoch == drain.epoch),
		.sharedCleanupSatisfied = a_receipt.sharedCleanupSatisfied,
		.memoryAdmissionSatisfied = a_receipt.memoryAdmissionSatisfied,
		.intermediate = {
			.observed = true,
			.pendingAtBegin = drain.priorCleanupDebt,
			.lastIssuedAtBegin = drain.retirementSerialAtBegin,
			.ownedLastIssued = a_receipt.ownedRetirementSerial,
			.currentLastIssued = vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire),
			.completedSerial = completedSerial,
			.pendingSets = pendingCount,
			.pending = std::span(pending).first(pendingCount),
			.admissionBlocked = metrics.retirementDeferrals != 0,
			.fenceFailed = drain.retirementFailureSerialAtBegin == UINT64_MAX ||
	                       vrRenderScaleCleanupFailureSerial.load(std::memory_order_acquire) != drain.retirementFailureSerialAtBegin,
		},
		.engine = engine,
		.trim = {
			.observed = true,
			.pendingAtBegin = drain.priorCleanupDebt,
			.required = trim.ownerEpoch == drain.epoch,
			.ownerEpoch = trim.ownerEpoch,
			.pending = trim.pending,
			.cleanupOnlyRapidRelatch = trim.reason == VRRenderScaleMemoryTrimReason::RapidRelatch,
			.completedSuccessfully = trim.lastSucceeded,
			.fenceFailures = trim.fenceFailures,
			.failures = metrics.memoryTrimFailures,
		},
	});
}

void Upscaling::RevalidateVRRenderScaleOwnedRelease()
{
	const std::scoped_lock lock(submitStageVendorResumeStableEyeMaskMutex);
	if (submitStageOwnedReleaseReceipt.consumed &&
		submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire) &&
		!CanUseVRRenderScaleOwnedRelease(submitStageOwnedReleaseReceipt)) {
		submitStageVendorResumeProofDrivenRelease.store(false, std::memory_order_release);
		ClearSubmitStageVendorResumeStability();
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::ProofRevoked, "owned_release_evidence_changed");
#endif
	}
}

void Upscaling::ClearVRFSRRelatchDrainGuard()
{
	vrFSRRelatchDrainGeneration.store(0, std::memory_order_release);
	vrFSRRelatchDrainLogged.store(false, std::memory_order_release);
}

void Upscaling::ClearVRRenderScaleMemoryRelief()
{
	vrRenderScaleMemoryReliefEndFrame.store(0, std::memory_order_release);
	vrRenderScaleMemoryReliefCleanEyeMask.store(0, std::memory_order_release);
	vrRenderScaleMemoryReliefLogged.store(false, std::memory_order_release);
}

bool Upscaling::IsVRRenderScaleMemoryReliefActive()
{
	if (!globals::game::isVR)
		return false;

	const uint32_t reliefEndFrame = vrRenderScaleMemoryReliefEndFrame.load(std::memory_order_acquire);
	if (reliefEndFrame == 0)
		return false;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	if (currentFrame > reliefEndFrame) {
		ClearVRRenderScaleMemoryRelief();
		logger::debug("[VRRenderScale] Cleared memory relief after cooldown expiry.");
		return false;
	}

	if (!vrRenderScaleMemoryReliefLogged.exchange(true, std::memory_order_acq_rel)) {
		logger::debug("[VRRenderScale] Memory relief active until clean full-eye evaluation or frame {}.", reliefEndFrame);
	}
	return true;
}

bool Upscaling::HasPendingVRIntermediateTextureCleanup() const
{
	return !retiredVRIntermediateTextures.empty() ||
	       deferredVRIntermediateTextureCleanupFrame != 0 ||
	       vrIntermediateTextureCleanupFence.get() != nullptr;
}

bool Upscaling::CanAdmitVRIntermediateRetirement(uint64_t a_epoch)
{
	ServiceVRIntermediateTextureCleanup(true);
	if (retiredVRIntermediateTextures.size() < kVRRetiredIntermediateTextureMaxSets) {
		vrIntermediateRetirementCapacityLogged.store(false, std::memory_order_release);
		UpdateVRIntermediateRetirementSnapshot(false);
		return true;
	}

	UpdateVRIntermediateRetirementSnapshot(true);
	if (!vrIntermediateRetirementCapacityLogged.exchange(true, std::memory_order_acq_rel)) {
		logger::warn(
			"[VRRenderScale] Deferred transition epoch={} because {} retired intermediate set(s) are still GPU-owned.",
			a_epoch,
			retiredVRIntermediateTextures.size());
	}
	return false;
}

void Upscaling::UpdateVRIntermediateRetirementSnapshot(bool a_capacityBlocked)
{
	VRRenderScaleRetirementSnapshot snapshot{};
	snapshot.pendingSets = static_cast<uint32_t>(retiredVRIntermediateTextures.size());
	snapshot.nextCleanupFrame = deferredVRIntermediateTextureCleanupFrame;
	snapshot.fencePending = vrIntermediateTextureCleanupFence.get() != nullptr;
	snapshot.capacityBlocked = a_capacityBlocked;
	if (!retiredVRIntermediateTextures.empty()) {
		snapshot.oldestEpoch = retiredVRIntermediateTextures.front().transitionEpoch;
		snapshot.newestEpoch = retiredVRIntermediateTextures.back().transitionEpoch;
	}

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	const auto& engineRetirement = vrRenderScaleTransitionController.engineTargetRetirement;
	if (engineRetirement.pending) {
		const uint32_t availableSets = std::numeric_limits<uint32_t>::max() - snapshot.pendingSets;
		snapshot.pendingSets += std::min(engineRetirement.pendingGenerations, availableSets);
		if (snapshot.oldestEpoch == 0 ||
			(engineRetirement.oldestEpoch != 0 && engineRetirement.oldestEpoch < snapshot.oldestEpoch)) {
			snapshot.oldestEpoch = engineRetirement.oldestEpoch;
		}
		snapshot.newestEpoch = std::max(snapshot.newestEpoch, engineRetirement.newestEpoch);
		const uint32_t engineCleanupFrame = globals::state ?
		                                        std::max(globals::state->frameCount, 1u) + 1u :
		                                        1u;
		if (snapshot.nextCleanupFrame == 0 || engineCleanupFrame < snapshot.nextCleanupFrame)
			snapshot.nextCleanupFrame = engineCleanupFrame;
		snapshot.fencePending = snapshot.fencePending || engineRetirement.fencePending;
		snapshot.capacityBlocked = snapshot.capacityBlocked || engineRetirement.capacityBlocked;
	}
	const auto& previous = vrRenderScaleTransitionController.retirement;
	if (previous.pendingSets == snapshot.pendingSets &&
		previous.oldestEpoch == snapshot.oldestEpoch &&
		previous.newestEpoch == snapshot.newestEpoch &&
		previous.nextCleanupFrame == snapshot.nextCleanupFrame &&
		previous.fencePending == snapshot.fencePending &&
		previous.capacityBlocked == snapshot.capacityBlocked) {
		return;
	}

	vrRenderScaleTransitionController.retirement = snapshot;
	if (vrRenderScaleTransitionController.metrics.current.valid) {
		vrRenderScaleTransitionController.metrics.current.peakRetiredSets = std::max(
			vrRenderScaleTransitionController.metrics.current.peakRetiredSets,
			snapshot.pendingSets);
	}
	++vrRenderScaleTransitionController.revision;
}

bool Upscaling::HasPendingVREngineTargetRetirement() const
{
	return retiredVREngineTargetGeneration.has_value() &&
	       !retiredVREngineTargetGeneration->resources.empty();
}

bool Upscaling::CanAdmitVREngineTargetRetirement(uint64_t a_epoch)
{
	if (ServiceVREngineTargetRetirement("relatch admission")) {
		vrEngineTargetRetirementCapacityLogged.store(false, std::memory_order_release);
		return true;
	}

	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		vrRenderScaleTransitionController.engineTargetRetirement.capacityBlocked = true;
		++vrRenderScaleTransitionController.revision;
	}
	UpdateVRIntermediateRetirementSnapshot(true);
	if (!vrEngineTargetRetirementCapacityLogged.exchange(true, std::memory_order_acq_rel)) {
		logger::warn(
			"[VRRenderScale] Deferred transition epoch={} because {} engine target reference(s) are still GPU-owned.",
			a_epoch,
			retiredVREngineTargetGeneration ? retiredVREngineTargetGeneration->resources.size() : 0u);
	}
	return false;
}

void Upscaling::QueueVREngineTargetRetirement(
	uint64_t a_epoch,
	bool a_supported,
	uint32_t a_capturedPointerCount,
	uint32_t a_aliasedPointerCount,
	uint32_t a_provenPointerCount,
	uint32_t a_retainedUnprovenPointerCount,
	uint32_t a_replacedPointerCount,
	uint32_t a_poisonReferenceCount,
	uint32_t a_restoredPointerCount,
	std::vector<winrt::com_ptr<IUnknown>>&& a_resources)
{
	static std::atomic_bool loggedUnavailableRetirement{ false };
	if (!a_supported) {
		{
			std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
			auto& retirement = vrRenderScaleTransitionController.engineTargetRetirement;
			retirement.supported = false;
			retirement.pending = false;
			retirement.capturedPointerCount = 0;
			retirement.aliasedPointerCount = 0;
			retirement.provenPointerCount = 0;
			retirement.retainedUnprovenPointerCount = 0;
			retirement.replacedPointerCount = 0;
			retirement.poisonReferenceCount = 0;
			retirement.restoredPointerCount = 0;
			retirement.pendingReleaseCount = 0;
			retirement.fencePending = false;
			retirement.capacityBlocked = false;
			++vrRenderScaleTransitionController.revision;
		}
		UpdateVRIntermediateRetirementSnapshot(false);
		if (!loggedUnavailableRetirement.exchange(true, std::memory_order_acq_rel)) {
			logger::warn(
				"[VRRenderScale] Engine target generation retirement is safety-disabled because ownership-safe reclamation is unavailable; recreated targets will retain vanilla ownership behavior.");
		}
		return;
	}

	loggedUnavailableRetirement.store(false, std::memory_order_release);
	const uint32_t queuedReleaseCount = static_cast<uint32_t>(std::min<size_t>(
		a_resources.size(),
		std::numeric_limits<uint32_t>::max()));
	if (a_provenPointerCount > a_capturedPointerCount ||
		a_retainedUnprovenPointerCount > a_capturedPointerCount - a_provenPointerCount ||
		a_replacedPointerCount > a_provenPointerCount ||
		static_cast<uint64_t>(a_replacedPointerCount) +
				a_poisonReferenceCount !=
			queuedReleaseCount) {
		for (auto& resource : a_resources)
			resource.detach();
		InvalidateVREngineTargetOwnershipProvenance(*this);
		logger::error(
			"[VRRenderScale] Engine target provenance accounting failed; retained {} reference(s) and invalidated the ledger. epoch={} captured={} proven={} replaced={} poison={}",
			queuedReleaseCount,
			a_epoch,
			a_capturedPointerCount,
			a_provenPointerCount,
			a_replacedPointerCount,
			a_poisonReferenceCount);
		return;
	}
	if (!a_resources.empty()) {
		if (HasPendingVREngineTargetRetirement()) {
			// Admission prevents this path. If that invariant is ever broken,
			// retain vanilla's leaked references instead of releasing resources
			// that may still be owned by in-flight GPU work.
			for (auto& resource : a_resources)
				resource.detach();
			logger::error(
				"[VRRenderScale] Engine target retirement admission invariant failed; retained {} displaced reference(s) without an unsafe early release. epoch={}",
				queuedReleaseCount,
				a_epoch);
			return;
		}

		retiredVREngineTargetGeneration.emplace();
		auto& pending = *retiredVREngineTargetGeneration;
		pending.oldestEpoch = a_epoch;
		pending.newestEpoch = a_epoch;
		pending.generationCount = 1;
		pending.resources = std::move(a_resources);
		vrEngineTargetRetirementFence = nullptr;
		vrEngineTargetRetirementFenceFailures = 0;
	}

	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& retirement = vrRenderScaleTransitionController.engineTargetRetirement;
		retirement.supported = true;
		retirement.pending = HasPendingVREngineTargetRetirement();
		retirement.oldestEpoch = retiredVREngineTargetGeneration ?
		                             retiredVREngineTargetGeneration->oldestEpoch :
		                             0;
		retirement.newestEpoch = retiredVREngineTargetGeneration ?
		                             retiredVREngineTargetGeneration->newestEpoch :
		                             a_epoch;
		retirement.pendingGenerations = retiredVREngineTargetGeneration ?
		                                    retiredVREngineTargetGeneration->generationCount :
		                                    0;
		retirement.capturedPointerCount = a_capturedPointerCount;
		retirement.aliasedPointerCount = a_aliasedPointerCount;
		retirement.provenPointerCount = a_provenPointerCount;
		retirement.retainedUnprovenPointerCount = a_retainedUnprovenPointerCount;
		retirement.replacedPointerCount = a_replacedPointerCount;
		retirement.poisonReferenceCount = a_poisonReferenceCount;
		retirement.restoredPointerCount = a_restoredPointerCount;
		retirement.pendingReleaseCount = retiredVREngineTargetGeneration ?
		                                     static_cast<uint32_t>(std::min<size_t>(
												 retiredVREngineTargetGeneration->resources.size(),
												 std::numeric_limits<uint32_t>::max())) :
		                                     0;
		retirement.lastReleasedPointerCount = 0;
		retirement.fenceFailures = 0;
		retirement.fencePending = false;
		retirement.capacityBlocked = false;
		++vrRenderScaleTransitionController.revision;
	}
	UpdateVRIntermediateRetirementSnapshot(false);

	if (a_restoredPointerCount != 0) {
		logger::warn(
			"[VRRenderScale] Restored {} engine target pointer(s) because recreation did not provide replacements. epoch={} captured={} proven={} retained-unproven={} repeated-identities={} replaced={}",
			a_restoredPointerCount,
			a_epoch,
			a_capturedPointerCount,
			a_provenPointerCount,
			a_retainedUnprovenPointerCount,
			a_aliasedPointerCount,
			a_replacedPointerCount);
	}
	if (queuedReleaseCount != 0 || a_retainedUnprovenPointerCount != 0) {
		logger::debug(
			"[VRRenderScale] Engine target provenance epoch={} captured={} proven={} queued={} retained-unproven={} repeated-identities={} restored={}",
			a_epoch,
			a_capturedPointerCount,
			a_provenPointerCount,
			queuedReleaseCount,
			a_retainedUnprovenPointerCount,
			a_aliasedPointerCount,
			a_restoredPointerCount);
	}
}

bool Upscaling::ServiceVREngineTargetRetirement(const char* a_reason)
{
	if (!HasPendingVREngineTargetRetirement())
		return true;

	const auto fenceResult = BeginOrPollVRIntermediateCleanupFence(
		vrEngineTargetRetirementFence,
		"VR engine target generation retirement");
	if (fenceResult == VRIntermediateCleanupFenceResult::Pending) {
		{
			std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
			auto& retirement = vrRenderScaleTransitionController.engineTargetRetirement;
			retirement.pending = true;
			retirement.fencePending = vrEngineTargetRetirementFence.get() != nullptr;
			retirement.capacityBlocked = false;
			++vrRenderScaleTransitionController.revision;
		}
		UpdateVRIntermediateRetirementSnapshot(false);
		return false;
	}

	if (fenceResult == VRIntermediateCleanupFenceResult::Failed) {
		RecordVRRenderScaleCleanupFailure();
		if (vrEngineTargetRetirementFenceFailures != std::numeric_limits<uint32_t>::max())
			++vrEngineTargetRetirementFenceFailures;
		{
			std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
			auto& retirement = vrRenderScaleTransitionController.engineTargetRetirement;
			retirement.pending = true;
			retirement.fenceFailures = vrEngineTargetRetirementFenceFailures;
			retirement.fencePending = false;
			++vrRenderScaleTransitionController.revision;
		}
		UpdateVRIntermediateRetirementSnapshot(false);
		if (vrEngineTargetRetirementFenceFailures == kVRRenderScaleMemoryTrimMaxFenceFailures) {
			logger::warn(
				"[VRRenderScale] Engine target retirement fence failed {} times; retaining {} old reference(s) and retrying without an unsafe release.",
				vrEngineTargetRetirementFenceFailures,
				retiredVREngineTargetGeneration->resources.size());
		}
		return false;
	}

	const uint32_t releasedPointerCount = static_cast<uint32_t>(std::min<size_t>(
		retiredVREngineTargetGeneration->resources.size(),
		std::numeric_limits<uint32_t>::max()));
	const uint64_t oldestEpoch = retiredVREngineTargetGeneration->oldestEpoch;
	const uint64_t newestEpoch = retiredVREngineTargetGeneration->newestEpoch;
	const uint32_t generationCount = retiredVREngineTargetGeneration->generationCount;
	retiredVREngineTargetGeneration.reset();
	vrEngineTargetRetirementFence = nullptr;
	vrEngineTargetRetirementFenceFailures = 0;
	vrEngineTargetRetirementCapacityLogged.store(false, std::memory_order_release);
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& retirement = vrRenderScaleTransitionController.engineTargetRetirement;
		retirement.pending = false;
		retirement.oldestEpoch = oldestEpoch;
		retirement.newestEpoch = newestEpoch;
		retirement.pendingGenerations = 0;
		retirement.pendingReleaseCount = 0;
		retirement.lastReleasedPointerCount = releasedPointerCount;
		const uint64_t available = std::numeric_limits<uint64_t>::max() - retirement.totalReleasedPointerCount;
		retirement.totalReleasedPointerCount += std::min<uint64_t>(releasedPointerCount, available);
		if (retirement.completedCount != std::numeric_limits<uint32_t>::max())
			++retirement.completedCount;
		retirement.fenceFailures = 0;
		retirement.fencePending = false;
		retirement.capacityBlocked = false;
		++vrRenderScaleTransitionController.revision;
	}
	UpdateVRIntermediateRetirementSnapshot(false);
	logger::debug(
		"[VRRenderScale] Released {} displaced engine target reference(s) after GPU completion. generations={} epochs={}-{}{}{}",
		releasedPointerCount,
		generationCount,
		oldestEpoch,
		newestEpoch,
		a_reason && *a_reason ? " service=" : "",
		a_reason && *a_reason ? a_reason : "");
	SampleVRRenderScaleMemory(true, "post engine target retirement");
	return true;
}

Upscaling::VRRenderScaleCommonTargetOffer
Upscaling::PrepareVRRenderScaleCommonTargetResidencyDrain(
	uint64_t a_ownerEpoch,
	VRRenderScaleMemoryTrimReason a_reason)
{
	VRRenderScaleCommonTargetOffer offer{};
	if (!globals::game::isVR || !globals::d3d::context ||
		a_ownerEpoch == 0) {
		return offer;
	}

	// Remove every texture/view binding before the engine overwrites the target
	// table. The displaced owning references are retired after a GPU fence; this
	// is the resource-scoped equivalent of ClearState without invalidating
	// Skyrim's unrelated shader, sampler, and input-layout caches.
	UnbindUpscalingResources();
	ID3D11UnorderedAccessView* nullOMUAVs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
	globals::d3d::context->OMSetRenderTargetsAndUnorderedAccessViews(
		0,
		nullptr,
		nullptr,
		0,
		ARRAYSIZE(nullOMUAVs),
		nullOMUAVs,
		nullptr);
	if (globals::game::shadowState) {
		GET_INSTANCE_MEMBER(PSResourceModifiedBits, globals::game::shadowState)
		GET_INSTANCE_MEMBER(CSResourceModifiedBits, globals::game::shadowState)
		GET_INSTANCE_MEMBER(CSUAVModifiedBits, globals::game::shadowState)
		PSResourceModifiedBits = std::numeric_limits<uint32_t>::max();
		CSResourceModifiedBits = std::numeric_limits<uint32_t>::max();
		CSUAVModifiedBits = std::numeric_limits<uint32_t>::max();
		if (REL::Module::IsVR()) {
			auto& runtimeData = globals::game::shadowState->GetVRRuntimeData();
			runtimeData.OMUAVModifiedBits = std::numeric_limits<uint32_t>::max();
			runtimeData.SRVModifiedBits = std::numeric_limits<uint32_t>::max();
		}
	}
	if (globals::game::stateUpdateFlags)
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
	if (a_reason != VRRenderScaleMemoryTrimReason::None)
		offer = OfferVRRenderScaleCommonTargetResources(*this);
	// DXGI may defer OfferResources until Present/Flush. Keep the existing single
	// flush, but place it after the offer so the decommit can lower creator peak.
	globals::d3d::context->Flush();
	return offer;
}

void Upscaling::RecordVRRenderScaleCommonTargetResidencyDrain(
	uint64_t a_ownerEpoch,
	VRRenderScaleMemoryTrimReason a_reason,
	const VRRenderScaleCommonTargetOffer& a_offer)
{
	if (a_ownerEpoch == 0 ||
		a_reason == VRRenderScaleMemoryTrimReason::None) {
		return;
	}
	const bool succeeded = a_offer.Succeeded();
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& trim = vrRenderScaleTransitionController.memoryTrim;
		trim.reason = a_reason;
		trim.ownerEpoch = a_ownerEpoch;
		trim.lastOfferedResourceCount =
			succeeded ? a_offer.resourceCount : 0;
		trim.lastOfferUsedDecommit =
			succeeded && a_offer.usedDecommit;
		if (succeeded) {
			if (trim.preRecreateDrainCount !=
				std::numeric_limits<uint32_t>::max()) {
				++trim.preRecreateDrainCount;
			}
		} else if (trim.preRecreateDrainFailures !=
				   std::numeric_limits<uint32_t>::max()) {
			++trim.preRecreateDrainFailures;
		}

		auto recordMetricsDrain =
			[&](VRRenderScaleTransitionMetrics& a_metrics) {
				if (!a_metrics.valid ||
					a_metrics.transitionEpoch != a_ownerEpoch) {
					return false;
				}
				if (succeeded) {
					if (a_metrics.memoryPreRecreateDrainCount !=
						std::numeric_limits<uint32_t>::max()) {
						++a_metrics.memoryPreRecreateDrainCount;
					}
				} else if (a_metrics.memoryPreRecreateDrainFailures !=
						   std::numeric_limits<uint32_t>::max()) {
					++a_metrics.memoryPreRecreateDrainFailures;
				}
				return true;
			};
		[[maybe_unused]] bool recorded = recordMetricsDrain(
			vrRenderScaleTransitionController.metrics.current);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!recorded) {
			for (auto& archived :
				vrRenderScaleTransitionController.metrics.recent) {
				if (recordMetricsDrain(archived))
					break;
			}
		}
#endif
		++vrRenderScaleTransitionController.revision;
	}

	if (succeeded) {
		logger::debug(
			"[VRRenderScale][Memory] Offered {} common target resource(s) before recreate. reason={} ownerEpoch={} decommit={}",
			a_offer.resourceCount,
			GetVRRenderScaleMemoryTrimReasonName(a_reason),
			a_ownerEpoch,
			BoolText(a_offer.usedDecommit));
	} else {
		logger::warn(
			"[VRRenderScale][Memory] Common-target pre-recreate offer unavailable. reason={} ownerEpoch={} candidates={} result=0x{:08X}",
			GetVRRenderScaleMemoryTrimReasonName(a_reason),
			a_ownerEpoch,
			a_offer.resourceCount,
			static_cast<uint32_t>(a_offer.result));
	}
}

bool Upscaling::ArmVRRenderScaleMemoryTrim(uint64_t a_ownerEpoch, VRRenderScaleMemoryTrimReason a_reason)
{
	if (!globals::game::isVR || !globals::d3d::device || !globals::d3d::context ||
		a_ownerEpoch == 0 || a_reason == VRRenderScaleMemoryTrimReason::None) {
		return false;
	}

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	vrRenderScaleMemoryTrimFence = nullptr;
	vrRenderScaleMemoryTrimOwnerEpoch = a_ownerEpoch;
	vrRenderScaleMemoryTrimPendingReason = a_reason;
	vrRenderScaleMemoryTrimRequestedFrame = currentFrame;
	vrRenderScaleMemoryTrimFenceFailures = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& trim = vrRenderScaleTransitionController.memoryTrim;
		if (trim.ownerEpoch != a_ownerEpoch) {
			trim.lastOfferedResourceCount = 0;
			trim.lastOfferUsedDecommit = false;
		}
		trim.pending = true;
		trim.reason = a_reason;
		trim.ownerEpoch = a_ownerEpoch;
		trim.requestedFrame = currentFrame;
		trim.completedFrame = 0;
		trim.fenceFailures = 0;
		trim.lastSucceeded = false;
		++vrRenderScaleTransitionController.revision;
	}
	vrRenderScaleMemoryTrimPending.store(true, std::memory_order_release);
	logger::debug(
		"[VRRenderScale][Memory] Armed GPU-fenced DXGI trim. reason={} ownerEpoch={} frame={}",
		GetVRRenderScaleMemoryTrimReasonName(a_reason),
		a_ownerEpoch,
		currentFrame);

	// Place the event after the recreation/recovery work immediately. Polling is
	// non-blocking and Trim is not called until the GPU has crossed this point.
	ServiceVRRenderScaleMemoryTrim("arm");
	if (HasPendingVRRenderScaleMemoryTrim() && globals::d3d::context)
		globals::d3d::context->Flush();
	return true;
}

bool Upscaling::ServiceVRRenderScaleMemoryTrim(const char* a_reason)
{
	if (!HasPendingVRRenderScaleMemoryTrim())
		return true;

	const auto fenceResult = BeginOrPollVRIntermediateCleanupFence(
		vrRenderScaleMemoryTrimFence,
		"VR render-scale common-target trim");
	if (fenceResult == VRIntermediateCleanupFenceResult::Pending)
		return false;

	if (fenceResult == VRIntermediateCleanupFenceResult::Failed) {
		RecordVRRenderScaleCleanupFailure();
		++vrRenderScaleMemoryTrimFenceFailures;
		{
			std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
			vrRenderScaleTransitionController.memoryTrim.fenceFailures = vrRenderScaleMemoryTrimFenceFailures;
			++vrRenderScaleTransitionController.revision;
		}
		if (vrRenderScaleMemoryTrimFenceFailures < kVRRenderScaleMemoryTrimMaxFenceFailures)
			return false;
	}

	const uint64_t ownerEpoch = vrRenderScaleMemoryTrimOwnerEpoch;
	const auto trimReason = vrRenderScaleMemoryTrimPendingReason;
	const uint32_t requestedFrame = vrRenderScaleMemoryTrimRequestedFrame;
	const uint32_t fenceFailures = vrRenderScaleMemoryTrimFenceFailures;
	const uint32_t completedFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	bool succeeded = false;
	HRESULT queryResult = E_FAIL;
	if (fenceResult == VRIntermediateCleanupFenceResult::Ready && globals::d3d::device) {
		winrt::com_ptr<IDXGIDevice3> trimDevice;
		queryResult = globals::d3d::device->QueryInterface(trimDevice.put());
		if (SUCCEEDED(queryResult) && trimDevice) {
			trimDevice->Trim();
			succeeded = true;
		}
	}

	vrRenderScaleMemoryTrimFence = nullptr;
	vrRenderScaleMemoryTrimOwnerEpoch = 0;
	vrRenderScaleMemoryTrimPendingReason = VRRenderScaleMemoryTrimReason::None;
	vrRenderScaleMemoryTrimRequestedFrame = 0;
	vrRenderScaleMemoryTrimFenceFailures = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& trim = vrRenderScaleTransitionController.memoryTrim;
		trim.pending = false;
		trim.reason = trimReason;
		trim.ownerEpoch = ownerEpoch;
		trim.requestedFrame = requestedFrame;
		trim.completedFrame = completedFrame;
		trim.lastSucceeded = succeeded;
		if (succeeded) {
			if (trim.completedCount != std::numeric_limits<uint32_t>::max())
				++trim.completedCount;
		} else if (trim.failures != std::numeric_limits<uint32_t>::max()) {
			++trim.failures;
		}

		{
			auto recordMetricsTrim = [&](VRRenderScaleTransitionMetrics& a_metrics) {
				if (!a_metrics.valid || a_metrics.transitionEpoch != ownerEpoch)
					return false;
				if (succeeded) {
					if (a_metrics.memoryTrimCount != std::numeric_limits<uint32_t>::max())
						++a_metrics.memoryTrimCount;
				} else if (a_metrics.memoryTrimFailures != std::numeric_limits<uint32_t>::max()) {
					++a_metrics.memoryTrimFailures;
				}
				return true;
			};

			[[maybe_unused]] bool recorded = recordMetricsTrim(vrRenderScaleTransitionController.metrics.current);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (!recorded) {
				for (auto& archived : vrRenderScaleTransitionController.metrics.recent) {
					if (recordMetricsTrim(archived))
						break;
				}
			}
#endif
		}

		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (trimReason == VRRenderScaleMemoryTrimReason::PostLoad &&
			recovery.active && recovery.recoveryEpoch == ownerEpoch) {
			recovery.trimCompleted = true;
			recovery.trimSucceeded = succeeded;
		}
		++vrRenderScaleTransitionController.revision;
	}
	vrRenderScaleMemoryTrimPending.store(false, std::memory_order_release);

	if (succeeded) {
		logger::debug(
			"[VRRenderScale][Memory] Completed GPU-fenced DXGI trim. reason={} ownerEpoch={} requestedFrame={} completedFrame={}{}{}",
			GetVRRenderScaleMemoryTrimReasonName(trimReason),
			ownerEpoch,
			requestedFrame,
			completedFrame,
			a_reason && *a_reason ? " service=" : "",
			a_reason && *a_reason ? a_reason : "");
	} else {
		logger::warn(
			"[VRRenderScale][Memory] DXGI trim unavailable. reason={} ownerEpoch={} fenceFailures={} queryResult=0x{:08X}",
			GetVRRenderScaleMemoryTrimReasonName(trimReason),
			ownerEpoch,
			fenceFailures,
			static_cast<uint32_t>(queryResult));
	}
	SampleVRRenderScaleMemory(true, succeeded ? "post DXGI trim" : "DXGI trim unavailable");
	return true;
}

bool Upscaling::HasPendingVRRenderScaleMemoryTrim() const
{
	return vrRenderScaleMemoryTrimPending.load(std::memory_order_acquire);
}

bool Upscaling::SampleVRRenderScaleMemory(bool a_force, const char* a_reason)
{
	if (!globals::game::isVR || !globals::d3d::device)
		return false;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	if (!a_force &&
		currentFrame != 0 &&
		vrRenderScaleMemoryLastSampleFrame != 0 &&
		ElapsedFrames(vrRenderScaleMemoryLastSampleFrame, currentFrame) < kVRRenderScaleMemorySampleIntervalFrames) {
		return vrRenderScaleMemorySnapshotValid.load(std::memory_order_acquire);
	}
	vrRenderScaleMemoryLastSampleFrame = currentFrame;
	uint64_t transitionEpoch = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		transitionEpoch = vrRenderScaleTransitionController.targetEpoch;
	}
	const auto systemCommit = QueryVRRenderScaleSystemCommit();
	const auto populateSystemCommit = [&](VRRenderScaleMemorySnapshot& a_snapshot) {
		a_snapshot.systemCommitValid = systemCommit.valid;
		a_snapshot.systemCommitBytes = systemCommit.usageBytes;
		a_snapshot.systemCommitLimitBytes = systemCommit.limitBytes;
		a_snapshot.systemCommitHeadroomBytes = systemCommit.headroomBytes;
		a_snapshot.systemCommitRatio = systemCommit.ratio;
#ifdef DEVBENCH_BRIDGE_ENABLED
		a_snapshot.processPrivateUsageValid = systemCommit.processPrivateUsageValid;
		a_snapshot.processPrivateUsageBytes = systemCommit.processPrivateUsageBytes;
#endif
	};
	const auto publishInvalidSample = [&]() {
		VRRenderScaleMemorySnapshot snapshot{};
		snapshot.sampleFrame = currentFrame;
		snapshot.transitionEpoch = transitionEpoch;
		populateSystemCommit(snapshot);
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		snapshot.pressure = vrRenderScaleTransitionController.memory.pressure;
		snapshot.pressureSinceFrame = vrRenderScaleTransitionController.memory.pressureSinceFrame;
		vrRenderScaleTransitionController.memory = snapshot;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid) {
			metrics.peakUsageBytes = std::max(metrics.peakUsageBytes, snapshot.currentUsageBytes);
			metrics.peakSystemCommitBytes = std::max(metrics.peakSystemCommitBytes, snapshot.systemCommitBytes);
#ifdef DEVBENCH_BRIDGE_ENABLED
			metrics.peakProcessPrivateUsageBytes = std::max(metrics.peakProcessPrivateUsageBytes, snapshot.processPrivateUsageBytes);
#endif
			if (static_cast<uint32_t>(snapshot.pressure) > static_cast<uint32_t>(metrics.peakPressure))
				metrics.peakPressure = snapshot.pressure;
		}
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (recovery.active) {
			recovery.lastSampleFrame = currentFrame;
			recovery.peakUsageBytes = std::max(recovery.peakUsageBytes, snapshot.currentUsageBytes);
			recovery.peakSystemCommitBytes = std::max(recovery.peakSystemCommitBytes, snapshot.systemCommitBytes);
#ifdef DEVBENCH_BRIDGE_ENABLED
			recovery.peakProcessPrivateUsageBytes = std::max(recovery.peakProcessPrivateUsageBytes, snapshot.processPrivateUsageBytes);
#endif
			if (static_cast<uint32_t>(snapshot.pressure) > static_cast<uint32_t>(recovery.peakPressure))
				recovery.peakPressure = snapshot.pressure;
		}
		++vrRenderScaleTransitionController.revision;
		vrRenderScaleMemorySnapshotValid.store(false, std::memory_order_release);
	};

	const auto observation = Util::GpuMemoryBudget::Get().Sample(globals::d3d::device, 0, true);
	const auto& info = observation.local;
	if (!observation.Fresh(GetTickCount64())) {
		publishInvalidSample();
		return false;
	}

	VRRenderScaleMemorySnapshot snapshot{};
	snapshot.valid = true;
	snapshot.sampleFrame = currentFrame;
	snapshot.transitionEpoch = transitionEpoch;
	populateSystemCommit(snapshot);
	snapshot.budgetBytes = info.Budget;
	snapshot.currentUsageBytes = info.CurrentUsage;
	snapshot.currentReservationBytes = info.CurrentReservation;
	snapshot.availableForReservationBytes = info.AvailableForReservation;
	snapshot.headroomBytes = info.Budget > info.CurrentUsage ? info.Budget - info.CurrentUsage : 0u;
	snapshot.usageRatio = static_cast<double>(info.CurrentUsage) / static_cast<double>(info.Budget);
	if (snapshot.usageRatio >= 0.95 || snapshot.headroomBytes <= kVRRenderScaleCriticalHeadroomBytes) {
		snapshot.observedPressure = VRRenderScaleMemoryPressure::Critical;
	} else if (snapshot.usageRatio >= 0.875 || snapshot.headroomBytes <= kVRRenderScaleHighHeadroomBytes) {
		snapshot.observedPressure = VRRenderScaleMemoryPressure::High;
	} else if (snapshot.usageRatio >= 0.75 || snapshot.headroomBytes <= kVRRenderScaleElevatedHeadroomBytes) {
		snapshot.observedPressure = VRRenderScaleMemoryPressure::Elevated;
	} else {
		snapshot.observedPressure = VRRenderScaleMemoryPressure::Normal;
	}

	VRRenderScaleMemoryPressure previousPressure = VRRenderScaleMemoryPressure::Unknown;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& previous = vrRenderScaleTransitionController.memory;
		previousPressure = previous.pressure;
		snapshot.pressure = snapshot.observedPressure;
		if (previous.valid && previous.pressure != VRRenderScaleMemoryPressure::Unknown) {
			const bool observedLower =
				static_cast<uint32_t>(snapshot.observedPressure) < static_cast<uint32_t>(previous.pressure);
			if (observedLower) {
				bool recoveryHealthy = false;
				switch (previous.pressure) {
				case VRRenderScaleMemoryPressure::Critical:
					recoveryHealthy = snapshot.usageRatio <= 0.90 && snapshot.headroomBytes >= kVRRenderScaleCriticalRecoveryHeadroomBytes;
					break;
				case VRRenderScaleMemoryPressure::High:
					recoveryHealthy = snapshot.usageRatio <= 0.82 && snapshot.headroomBytes >= kVRRenderScaleHighRecoveryHeadroomBytes;
					break;
				case VRRenderScaleMemoryPressure::Elevated:
					recoveryHealthy = snapshot.usageRatio <= 0.70 && snapshot.headroomBytes >= kVRRenderScaleElevatedRecoveryHeadroomBytes;
					break;
				default:
					recoveryHealthy = true;
					break;
				}

				const bool distinctFrame = previous.sampleFrame != currentFrame;
				snapshot.recoverySamples = recoveryHealthy ?
				                               previous.recoverySamples + static_cast<uint32_t>(distinctFrame) :
				                               0u;
				if (snapshot.recoverySamples < kVRRenderScaleMemoryRecoverySamples) {
					snapshot.pressure = previous.pressure;
				} else {
					snapshot.recoverySamples = 0;
				}
			}
		}
		snapshot.pressureSinceFrame =
			snapshot.pressure == previous.pressure && previous.pressureSinceFrame != 0 ?
				previous.pressureSinceFrame :
				currentFrame;
		vrRenderScaleTransitionController.memory = snapshot;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid) {
			metrics.peakUsageBytes = std::max(metrics.peakUsageBytes, snapshot.currentUsageBytes);
			metrics.peakSystemCommitBytes = std::max(metrics.peakSystemCommitBytes, snapshot.systemCommitBytes);
#ifdef DEVBENCH_BRIDGE_ENABLED
			metrics.peakProcessPrivateUsageBytes = std::max(metrics.peakProcessPrivateUsageBytes, snapshot.processPrivateUsageBytes);
#endif
			if (static_cast<uint32_t>(snapshot.pressure) > static_cast<uint32_t>(metrics.peakPressure))
				metrics.peakPressure = snapshot.pressure;
		}
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (recovery.active) {
			recovery.lastSampleFrame = currentFrame;
			recovery.peakUsageBytes = std::max(recovery.peakUsageBytes, snapshot.currentUsageBytes);
			recovery.peakSystemCommitBytes = std::max(recovery.peakSystemCommitBytes, snapshot.systemCommitBytes);
#ifdef DEVBENCH_BRIDGE_ENABLED
			recovery.peakProcessPrivateUsageBytes = std::max(recovery.peakProcessPrivateUsageBytes, snapshot.processPrivateUsageBytes);
#endif
			if (static_cast<uint32_t>(snapshot.pressure) > static_cast<uint32_t>(recovery.peakPressure))
				recovery.peakPressure = snapshot.pressure;
		}
		++vrRenderScaleTransitionController.revision;
		vrRenderScaleMemorySnapshotValid.store(true, std::memory_order_release);
	}
	if (snapshot.pressure != previousPressure) {
		const bool severe =
			snapshot.pressure == VRRenderScaleMemoryPressure::High ||
			snapshot.pressure == VRRenderScaleMemoryPressure::Critical;
		if (severe) {
			logger::warn(
				"[VRRenderScale][Memory] Pressure {} -> {} at {:.1f}% usage with {}MiB headroom.",
				GetVRRenderScaleMemoryPressureName(previousPressure),
				GetVRRenderScaleMemoryPressureName(snapshot.pressure),
				snapshot.usageRatio * 100.0,
				snapshot.headroomBytes / kVRRenderScaleMiB);
		} else if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRRenderScale][Memory] Pressure {} -> {} at {:.1f}% usage with {}MiB headroom.",
				GetVRRenderScaleMemoryPressureName(previousPressure),
				GetVRRenderScaleMemoryPressureName(snapshot.pressure),
				snapshot.usageRatio * 100.0,
				snapshot.headroomBytes / kVRRenderScaleMiB);
		}
	}

	if (a_force && ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Memory] epoch={} frame={} usage={}MiB budget={}MiB headroom={}MiB reservation={}MiB availableReservation={}MiB ratio={:.3f} systemCommit={}MiB systemLimit={}MiB systemHeadroom={}MiB systemRatio={:.3f} observed={} pressure={} recoverySamples={}{}{}",
			snapshot.transitionEpoch,
			snapshot.sampleFrame,
			snapshot.currentUsageBytes / kVRRenderScaleMiB,
			snapshot.budgetBytes / kVRRenderScaleMiB,
			snapshot.headroomBytes / kVRRenderScaleMiB,
			snapshot.currentReservationBytes / kVRRenderScaleMiB,
			snapshot.availableForReservationBytes / kVRRenderScaleMiB,
			snapshot.usageRatio,
			snapshot.systemCommitBytes / kVRRenderScaleMiB,
			snapshot.systemCommitLimitBytes / kVRRenderScaleMiB,
			snapshot.systemCommitHeadroomBytes / kVRRenderScaleMiB,
			snapshot.systemCommitRatio,
			GetVRRenderScaleMemoryPressureName(snapshot.observedPressure),
			GetVRRenderScaleMemoryPressureName(snapshot.pressure),
			snapshot.recoverySamples,
			a_reason && *a_reason ? " reason=" : "",
			a_reason && *a_reason ? a_reason : "");
	}
	return true;
}
