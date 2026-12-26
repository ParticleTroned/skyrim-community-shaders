#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Hooks.h"
#include "Menu.h"
#include "RE/M/MapMenu.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	bool IsVRRenderScaleResolutionPlanExact(
		const Upscaling::RuntimeResolutionPlan& a_plan,
		const Upscaling::PerfModeState::BootSnapshot& a_boot)
	{
		if (!a_boot.renderEyeWidth ||
			!a_boot.renderEyeHeight ||
			!a_boot.displayEyeWidth ||
			!a_boot.displayEyeHeight ||
			a_boot.renderEyeWidth > std::numeric_limits<uint32_t>::max() / 2u ||
			a_boot.displayEyeWidth > std::numeric_limits<uint32_t>::max() / 2u) {
			return false;
		}

		const uint32_t renderWidth = a_boot.renderEyeWidth * 2u;
		const uint32_t displayWidth = a_boot.displayEyeWidth * 2u;
		const auto matchesDimension = [](float a_actual, uint32_t a_expected) {
			return std::isfinite(a_actual) &&
			       a_actual > 0.0f &&
			       a_actual == static_cast<float>(a_expected);
		};
		return matchesDimension(a_plan.engineRenderSize.x, renderWidth) &&
		       matchesDimension(a_plan.engineRenderSize.y, a_boot.renderEyeHeight) &&
		       matchesDimension(a_plan.finalOutputSize.x, displayWidth) &&
		       matchesDimension(a_plan.finalOutputSize.y, a_boot.displayEyeHeight);
	}

	// Physical truth is intentionally independent from the presentation gate.
	// During a serialized COC handoff submitStageVendorAllowed is false until
	// this exact contract qualifies the gate, so folding it into physical
	// equality creates a self-blocking proof cycle.

	std::optional<VRSubmitStageMaskRepairProof>
	ValidateVRSubmitStageMaskRepairContract(
		const Upscaling& a_upscaling,
		const State* a_state,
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
		VRSubmitMaskSurface a_surface)
	{
		if (!globals::game::isVR ||
			!a_state ||
			a_eyeIndex >= 2 ||
			!a_colorUAV ||
			!a_depthSRV ||
			!a_upscaling.IsVRInitialLoadPresentationProtectionActive() ||
			!a_upscaling.IsVRPostLoadCompositorHoldActive() ||
			IsMainMenuContextActive() ||
			IsLoadingMenuContextActive() ||
			IsNonLoadingVRMenuPresentationContextActive() ||
			a_state->IsEngineSaveLoadActivityActive() ||
			a_state->pendingPostLoadRuntimeReset ||
			a_upscaling.postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
			a_upscaling.IsVRRelatchQueued() ||
			a_upscaling.IsPerfModeRenderTargetRecreateInProgress() ||
			a_upscaling.HasPendingVRUpscalingTransition() ||
			a_upscaling.pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
			HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling) ||
			a_upscaling.IsSubmitStageDeviceLost()) {
			return std::nullopt;
		}

		const uint32_t currentFrame = std::max(a_state->frameCount, 1u);
		if (!HasCompletedVRWorldFrameAfterLatestLoad(a_state) ||
			a_state->lastWorldRenderFrame != currentFrame ||
			a_state->lastCompletedWorldRenderFrame != currentFrame) {
			return std::nullopt;
		}

		const auto runtimeMethod = a_upscaling.GetRuntimeUpscaleMethod();
		const auto boot = a_upscaling.perfMode.GetBootSnapshot();
		const auto transition = a_upscaling.ReadVRRenderScalePresentationContract();
		const auto& plan = a_upscaling.GetRuntimeResolutionPlan();
		const bool input = a_surface == VRSubmitMaskSurface::Input;
		const auto eye = a_upscaling.BorrowVendorEye(a_eyeIndex);
		const auto* color = input ? eye.colorIn : eye.colorOut;
		const bool activeRenderScaleContract =
			a_upscaling.IsVRRenderScaleModeLatched() &&
			a_upscaling.IsPresentationUpscalingActive() &&
			IsVRRenderScaleAppliedVendorContractExact(
				transition,
				boot,
				runtimeMethod) &&
			plan.owner == Upscaling::ResolutionOwner::VRRenderScaleMode &&
			IsVRRenderScaleResolutionPlanExact(plan, boot);
		const auto& applied = transition.applied;
		if (IsSaveLoadTransitionContextActive(a_state) &&
			(!applied.transitionEpoch || !a_upscaling.CanActivateVRRenderScaleDuringStartupGrace(applied.transitionEpoch)))
			return std::nullopt;
		if (input && (!activeRenderScaleContract ||
						 transition.state != Upscaling::VRRenderScaleTransitionState::Stabilizing ||
						 !a_upscaling.IsVRStartupRenderScaleRequest(applied.transitionEpoch)))
			return std::nullopt;

		const bool stabilizingInactiveContract =
			transition.state ==
				Upscaling::VRRenderScaleTransitionState::Stabilizing &&
			applied.valid &&
			!applied.active &&
			applied.transitionEpoch != 0 &&
			transition.targetEpoch == applied.transitionEpoch &&
			applied.method == runtimeMethod &&
			applied.renderEyeWidth == applied.displayEyeWidth &&
			applied.renderEyeHeight == applied.displayEyeHeight;
		const bool fixedVendorSubmitStage =
			!a_upscaling.IsVRRenderScaleModeLatched() &&
			a_upscaling.IsPresentationUpscalingActive() &&
			IsVRFixedVendorRuntimeStableForPostLoad(a_upscaling) &&
			IsVRFixedVendorResolutionPlanOwnerExact(plan, runtimeMethod);
		if (a_upscaling.GetConfiguredUpscaleMethodForTransition() != runtimeMethod ||
			(!activeRenderScaleContract && !fixedVendorSubmitStage) ||
			HasPendingVRVendorRuntimeReset(a_upscaling, runtimeMethod) ||
			!plan.vendorMethod ||
			plan.upscaleMethod != runtimeMethod ||
			plan.menuContextActive ||
			plan.knownMenuContextActive ||
			plan.loadingMenuActive ||
			plan.perfModeRestartRequired ||
			!color ||
			!color->resource ||
			!color->uav ||
			a_colorUAV != color->uav.get()) {
			return std::nullopt;
		}

		winrt::com_ptr<ID3D11Resource> colorResource;
		winrt::com_ptr<ID3D11Resource> depthResource;
		a_colorUAV->GetResource(colorResource.put());
		a_depthSRV->GetResource(depthResource.put());
		const auto colorIdentity = GetCOMIdentityAddress(colorResource.get());
		if (!colorResource || !depthResource ||
			colorIdentity == 0 ||
			GetCOMIdentityAddress(color->resource.get()) !=
				colorIdentity) {
			return std::nullopt;
		}

		const uint32_t renderEyeWidth =
			activeRenderScaleContract ?
				boot.renderEyeWidth :
				std::max<uint32_t>(
					1u,
					ClampPositiveDimension(plan.engineRenderSize.x) / 2u);
		const uint32_t renderEyeHeight =
			activeRenderScaleContract ?
				boot.renderEyeHeight :
				ClampPositiveDimension(plan.engineRenderSize.y);
		const uint32_t displayEyeWidth =
			activeRenderScaleContract ?
				boot.displayEyeWidth :
				std::max<uint32_t>(
					1u,
					ClampPositiveDimension(plan.finalOutputSize.x) / 2u);
		const uint32_t displayEyeHeight =
			activeRenderScaleContract ?
				boot.displayEyeHeight :
				ClampPositiveDimension(plan.finalOutputSize.y);
		const uint32_t combinedRenderWidth =
			ClampPositiveDimension(plan.engineRenderSize.x);
		const uint32_t combinedDisplayWidth =
			ClampPositiveDimension(plan.finalOutputSize.x);
		// Physical screenSize follows the recreated engine targets in Render Scale;
		// fixed-vendor upscaling leaves those targets at compositor display size.
		const uint32_t stateScreenWidth =
			activeRenderScaleContract ? combinedRenderWidth : combinedDisplayWidth;
		const uint32_t stateScreenHeight =
			activeRenderScaleContract ? renderEyeHeight : displayEyeHeight;
		if (!renderEyeWidth ||
			!renderEyeHeight ||
			!displayEyeWidth ||
			!displayEyeHeight ||
			(combinedRenderWidth & 1u) != 0 ||
			(combinedDisplayWidth & 1u) != 0 ||
			combinedRenderWidth != renderEyeWidth * 2u ||
			combinedDisplayWidth != displayEyeWidth * 2u ||
			ClampPositiveDimension(a_state->screenSize.x) !=
				stateScreenWidth ||
			ClampPositiveDimension(a_state->screenSize.y) !=
				stateScreenHeight) {
			return std::nullopt;
		}

		// Reused inputs may be larger than the copied region. The compositor output must be exact.
		const uint32_t colorWidth = input ? renderEyeWidth : displayEyeWidth;
		const uint32_t colorHeight = input ? renderEyeHeight : displayEyeHeight;
		const auto matchesAllocation = [input, runtimeMethod](uint32_t allocation, uint32_t render, uint32_t display) {
			if (!input)
				return allocation == display;
			return allocation >= (runtimeMethod == Upscaling::UpscaleMethod::kFSR ? std::max(render, display) : render);
		};
		D3D11_TEXTURE2D_DESC colorDesc{};
		D3D11_TEXTURE2D_DESC depthDesc{};
		if (!TryGetTexture2DDesc(colorResource.get(), colorDesc) ||
			!TryGetTexture2DDesc(depthResource.get(), depthDesc) ||
			colorDesc.ArraySize != 1 ||
			colorDesc.MipLevels != 1 ||
			colorDesc.SampleDesc.Count != 1 ||
			!matchesAllocation(colorDesc.Width, renderEyeWidth, displayEyeWidth) ||
			!matchesAllocation(colorDesc.Height, renderEyeHeight, displayEyeHeight) ||
			depthDesc.ArraySize != 1 ||
			depthDesc.MipLevels != 1 ||
			depthDesc.SampleDesc.Count != 1 ||
			a_colorWidth != colorWidth ||
			a_colorHeight != colorHeight ||
			a_colorOffsetX != 0 ||
			a_colorOffsetY != 0 ||
			a_depthWidth != renderEyeWidth ||
			a_depthHeight != renderEyeHeight ||
			a_depthOffsetY != 0) {
			return std::nullopt;
		}

		auto* renderer = globals::game::renderer;
		if (!renderer)
			return std::nullopt;
		auto& mainDepth =
			renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		if (!mainDepth.texture ||
			!mainDepth.depthSRV ||
			a_depthSRV != REX::W32::AsReal(mainDepth.depthSRV) ||
			GetCOMIdentityAddress(depthResource.get()) !=
				GetCOMIdentityAddress(REX::W32::AsReal(mainDepth.texture))) {
			return std::nullopt;
		}

		const bool exactDepthLayout =
			depthDesc.Height == renderEyeHeight &&
			((depthDesc.Width == renderEyeWidth && a_depthOffsetX == 0) ||
				(depthDesc.Width == combinedRenderWidth &&
					a_depthOffsetX == a_eyeIndex * renderEyeWidth));
		if (!exactDepthLayout)
			return std::nullopt;
		// Preserve the original render-scale handoff rule while extending the same
		// proof type to PR12's fixed-vendor path. Stabilizing owns the mask deferral,
		// so its exact submit-stage repair is the evidence that may retire it.
		const bool exactStabilizingRenderScaleContract =
			activeRenderScaleContract &&
			transition.state ==
				Upscaling::VRRenderScaleTransitionState::Stabilizing;

		return VRSubmitStageMaskRepairProof{
			transition.state,
			runtimeMethod,
			activeRenderScaleContract ? boot.generation : 0u,
			colorIdentity,
			exactStabilizingRenderScaleContract ||
				(fixedVendorSubmitStage && stabilizingInactiveContract)
		};
	}

	bool IsVRFixedVendorResolutionPlanOwnerExact(
		const Upscaling::RuntimeResolutionPlan& a_plan,
		Upscaling::UpscaleMethod a_runtimeMethod)
	{
		if (!a_plan.vendorMethod ||
			a_plan.upscaleMethod != a_runtimeMethod) {
			return false;
		}

		if (a_plan.owner == Upscaling::ResolutionOwner::VendorDynamicResolution)
			return true;

		// Native AA/DLAA is still a live vendor evaluation, but its 1:1
		// resolution plan correctly remains Native because no downscale is
		// active. Accept only that exact 1:1 quality-zero contract.
		if (a_plan.owner != Upscaling::ResolutionOwner::Native ||
			a_plan.qualityMode != 0 ||
			!std::isfinite(a_plan.engineRenderSize.x) ||
			!std::isfinite(a_plan.engineRenderSize.y) ||
			!std::isfinite(a_plan.finalOutputSize.x) ||
			!std::isfinite(a_plan.finalOutputSize.y) ||
			a_plan.engineRenderSize.x <= 0.0f ||
			a_plan.engineRenderSize.y <= 0.0f ||
			a_plan.finalOutputSize.x <= 0.0f ||
			a_plan.finalOutputSize.y <= 0.0f) {
			return false;
		}

		return ClampPositiveDimension(a_plan.engineRenderSize.x) ==
		           ClampPositiveDimension(a_plan.finalOutputSize.x) &&
		       ClampPositiveDimension(a_plan.engineRenderSize.y) ==
		           ClampPositiveDimension(a_plan.finalOutputSize.y);
	}

	bool IsVRFixedVendorMaskRepairContractExact(
		const Upscaling& a_upscaling,
		const State* a_state,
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
		bool a_saveLoadException)
	{
		// Keep both the save-load exception and settled-frame proof fail-closed:
		// the live per-eye vendor path, current plan, dimensions, offsets, and
		// exact color/depth resources must all agree.
		if (!globals::game::isVR ||
			!a_state ||
			!a_colorUAV ||
			!a_depthSRV ||
			IsSaveLoadTransitionContextActive(a_state) != a_saveLoadException ||
			a_state->pendingPostLoadRuntimeReset ||
			IsLoadingMenuContextActive() ||
			IsNonLoadingVRMenuPresentationContextActive() ||
			HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling) ||
			!IsVRFixedVendorRuntimeStableForPostLoad(a_upscaling)) {
			return false;
		}

		const uint32_t currentFrame = std::max(a_state->frameCount, 1u);
		const uint32_t saveLoadStartFrame =
			a_state->worldLoadTransitionStartFrame.load(std::memory_order_acquire);
		if (!HasCompletedVRWorldFrameAfterLatestLoad(a_state) ||
			(saveLoadStartFrame != 0 &&
				a_state->lastCompletedWorldRenderFrame <= saveLoadStartFrame) ||
			a_state->lastWorldRenderFrame != currentFrame) {
			return false;
		}

		const auto runtimeMethod = a_upscaling.GetRuntimeUpscaleMethod();
		const auto& plan = a_upscaling.GetRuntimeResolutionPlan();
		if (!IsVRFixedVendorResolutionPlanOwnerExact(plan, runtimeMethod) ||
			plan.knownMenuContextActive ||
			plan.menuContextActive ||
			plan.loadingMenuActive ||
			plan.perfModeRestartRequired ||
			!std::isfinite(plan.finalOutputSize.x) ||
			!std::isfinite(plan.finalOutputSize.y) ||
			!std::isfinite(plan.engineRenderSize.x) ||
			!std::isfinite(plan.engineRenderSize.y) ||
			plan.finalOutputSize.x <= 0.0f ||
			plan.finalOutputSize.y <= 0.0f ||
			plan.engineRenderSize.x <= 0.0f ||
			plan.engineRenderSize.y <= 0.0f) {
			return false;
		}

		const uint32_t displayWidth = ClampPositiveDimension(plan.finalOutputSize.x);
		const uint32_t displayHeight = ClampPositiveDimension(plan.finalOutputSize.y);
		const uint32_t renderWidth = ClampPositiveDimension(plan.engineRenderSize.x);
		const uint32_t renderHeight = ClampPositiveDimension(plan.engineRenderSize.y);
		if (!displayWidth ||
			!displayHeight ||
			!renderWidth ||
			!renderHeight ||
			(displayWidth & 1u) != 0 ||
			(renderWidth & 1u) != 0 ||
			displayWidth != ClampPositiveDimension(a_state->screenSize.x) ||
			displayHeight != ClampPositiveDimension(a_state->screenSize.y) ||
			a_colorWidth != displayWidth / 2u ||
			a_colorHeight != displayHeight ||
			a_depthWidth != renderWidth / 2u ||
			a_depthHeight != renderHeight) {
			return false;
		}

		winrt::com_ptr<ID3D11Resource> colorResource;
		winrt::com_ptr<ID3D11Resource> depthResource;
		a_colorUAV->GetResource(colorResource.put());
		a_depthSRV->GetResource(depthResource.put());
		if (!colorResource || !depthResource)
			return false;

		D3D11_TEXTURE2D_DESC colorDesc{};
		D3D11_TEXTURE2D_DESC depthDesc{};
		if (!TryGetTexture2DDesc(colorResource.get(), colorDesc) ||
			!TryGetTexture2DDesc(depthResource.get(), depthDesc) ||
			colorDesc.ArraySize != 1 ||
			colorDesc.MipLevels != 1 ||
			colorDesc.SampleDesc.Count != 1 ||
			depthDesc.ArraySize != 1 ||
			depthDesc.MipLevels != 1 ||
			depthDesc.SampleDesc.Count != 1) {
			return false;
		}

		const bool colorRegionValid =
			a_colorOffsetX <= colorDesc.Width &&
			a_colorWidth <= colorDesc.Width - a_colorOffsetX &&
			a_colorOffsetY <= colorDesc.Height &&
			a_colorHeight <= colorDesc.Height - a_colorOffsetY;
		const bool exactPerEyeColorLayout =
			colorDesc.Width == displayWidth / 2u &&
			a_colorOffsetX == 0;
		const bool exactCombinedColorLayout =
			colorDesc.Width == displayWidth &&
			a_colorOffsetX == a_eyeIndex * (displayWidth / 2u);
		if (!colorRegionValid ||
			colorDesc.Height != displayHeight ||
			(!exactPerEyeColorLayout && !exactCombinedColorLayout)) {
			return false;
		}

		auto* renderer = globals::game::renderer;
		if (!renderer)
			return false;
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const auto* output = a_upscaling.BorrowVendorEye(eye).colorOut;
			if (!output || !output->resource || !output->uav)
				return false;
		}
		const auto colorIdentity = GetCOMIdentityAddress(colorResource.get());
		const auto* perEyeOutput = a_upscaling.BorrowVendorEye(a_eyeIndex).colorOut;
		const bool perEyeOutputOwned =
			GetCOMIdentityAddress(perEyeOutput->resource.get()) == colorIdentity;
		const auto& mainTarget =
			renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
		const bool combinedOutputOwned =
			(mainTarget.texture &&
				GetCOMIdentityAddress(REX::W32::AsReal(mainTarget.texture)) == colorIdentity) ||
			(a_upscaling.sharpenerTexture &&
				a_upscaling.sharpenerTexture->resource &&
				a_upscaling.sharpenerTexture->uav &&
				GetCOMIdentityAddress(a_upscaling.sharpenerTexture->resource.get()) == colorIdentity);
		if ((exactPerEyeColorLayout && !perEyeOutputOwned) ||
			(exactCombinedColorLayout && !combinedOutputOwned)) {
			return false;
		}

		auto& mainDepth =
			renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		if (!mainDepth.texture ||
			!mainDepth.depthSRV ||
			a_depthSRV != REX::W32::AsReal(mainDepth.depthSRV) ||
			GetCOMIdentityAddress(depthResource.get()) !=
				GetCOMIdentityAddress(REX::W32::AsReal(mainDepth.texture))) {
			return false;
		}

		const bool depthRegionValid =
			a_depthOffsetX <= depthDesc.Width &&
			a_depthWidth <= depthDesc.Width - a_depthOffsetX &&
			a_depthOffsetY <= depthDesc.Height &&
			a_depthHeight <= depthDesc.Height - a_depthOffsetY;
		const bool exactDepthLayout =
			(depthDesc.Width == displayWidth && depthDesc.Height == displayHeight) ||
			(depthDesc.Width == renderWidth && depthDesc.Height == renderHeight);
		return depthRegionValid &&
		       exactDepthLayout &&
		       a_depthOffsetX == a_eyeIndex * (renderWidth / 2u) &&
		       a_depthOffsetY == 0;
	}
}

bool Upscaling::IsVRNativeRestorePresentationGuardActive() const
{
	return GetVRNativeRestorePresentationGuardActiveEpoch() != 0;
}

bool Upscaling::IsVRRenderScaleStereoPresentationPacketCurrentLocked(
	const VRRenderScaleStereoPresentationPacket& a_packet,
	const VRRenderScaleHotPresentationContract& a_current) const
{
	if (!a_packet.IsValid() ||
		a_packet.contract.compositorCycleToken !=
			a_current.compositorCycleToken ||
		a_packet.resources->device.get() != globals::d3d::device ||
		a_packet.resources->revision !=
			vrRenderScaleStereoResourceRevision.load(
				std::memory_order_acquire) ||
		a_packet.resources->intermediateGeneration !=
			vrIntermediateTextureGeneration) {
		return false;
	}

	if (a_packet.contract.revision != a_current.revision &&
		(a_packet.contract.state != a_current.state ||
			a_packet.contract.targetEpoch != a_current.targetEpoch ||
			a_packet.contract.stateFrame != a_current.stateFrame ||
			a_packet.contract.postLoadRecoveryLoadingSerial !=
				a_current.postLoadRecoveryLoadingSerial ||
			!HasSameVRRenderScaleProfileContract(
				a_packet.contract.applied,
				a_current.applied) ||
			!HasSameVRRenderScaleProfileContract(
				a_packet.contract.stable,
				a_current.stable))) {
		return false;
	}

	const auto matches = [](const winrt::com_ptr<ID3D11Texture2D>& a_owned,
							 const eastl::unique_ptr<Texture2D>& a_currentTexture) {
		return a_owned.get() ==
		       (a_currentTexture ? a_currentTexture->resource.get() : nullptr);
	};
	const auto matchesContract = [&matches](
									 const winrt::com_ptr<ID3D11Texture2D>& a_owned,
									 const D3D11_TEXTURE2D_DESC& a_desc,
									 const eastl::unique_ptr<Texture2D>& a_currentTexture) {
		return matches(a_owned, a_currentTexture) &&
		       (!a_currentTexture ||
				   SameTexture2DDesc(a_desc, a_currentTexture->desc));
	};
	for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
		const auto& eye = a_packet.resources->eyes[eyeIndex];
		if (eye.contractGeneration != vrIntermediateTextureGeneration ||
			!matchesContract(
				eye.colorInput,
				eye.colorInputDesc,
				vrIntermediateColorIn[eyeIndex]) ||
			!matchesContract(
				eye.colorOutput,
				eye.colorOutputDesc,
				vrIntermediateColorOut[eyeIndex]) ||
			!matches(eye.depth, vrIntermediateDepth[eyeIndex]) ||
			!matches(eye.linearDepth, vrIntermediateLinearDepth[eyeIndex]) ||
			!matches(eye.motionVectors, vrIntermediateMotionVectors[eyeIndex]) ||
			!matches(eye.reactiveMask, vrIntermediateReactiveMask[eyeIndex]) ||
			!matches(eye.transparencyMask, vrIntermediateTransparencyMask[eyeIndex]) ||
			(eye.dlssSharpener &&
				!matches(
					eye.dlssSharpener,
					submitStageDLSSSharpenerTexture[eyeIndex]))) {
			return false;
		}
	}
	return true;
}

bool Upscaling::IsVRRenderScaleStablePresentationPacketCurrent(
	const VRRenderScaleStereoPresentationPacket& a_packet,
	vr::EVREye a_eye,
	const vr::Texture_t* a_texture,
	const vr::VRTextureBounds_t* a_bounds) const
{
	if (!globals::game::isVR ||
		!a_packet.IsValid() ||
		(a_eye != vr::Eye_Left && a_eye != vr::Eye_Right) ||
		!a_texture ||
		!a_texture->handle ||
		a_texture->eType != vr::TextureType_DirectX ||
		IsSubmitStageDeviceLost() ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		(globals::state && globals::state->pendingPostLoadRuntimeReset) ||
		vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire) != 0 ||
		vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
			std::memory_order_acquire) ||
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0) {
		return false;
	}

	winrt::com_ptr<ID3D11Texture2D> sourceTexture;
	sourceTexture.copy_from(
		static_cast<ID3D11Texture2D*>(a_texture->handle));
	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);
	winrt::com_ptr<ID3D11Device> sourceDevice;
	sourceTexture->GetDevice(sourceDevice.put());
	const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
	if (!sourceDevice ||
		!IsSupportedVRSubmitPresentationContract(
			sourceDesc.Format,
			a_texture->eColorSpace) ||
		sourceDesc.ArraySize != 1 ||
		sourceDesc.MipLevels != 1 ||
		sourceDesc.SampleDesc.Count != 1 ||
		!InputBoundsMatchCombinedStereoEye(a_bounds, eyeIndex)) {
		return false;
	}

	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	if (IsSubmitStageDeviceLost() ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		(globals::state && globals::state->pendingPostLoadRuntimeReset) ||
		vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire) != 0 ||
		vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
			std::memory_order_acquire) ||
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0) {
		return false;
	}
	if (sourceDevice.get() != a_packet.resources->device.get() ||
		!IsVRNativeEngineOutputSubmitTexture(sourceTexture.get())) {
		return false;
	}

	const std::scoped_lock packetLock(
		vrRenderScaleStereoPresentationPacketMutex);
	const std::scoped_lock controllerLock(
		vrRenderScaleTransitionControllerMutex);

	const auto current = CaptureVRRenderScaleHotPresentationContractLocked(
		a_packet.contract.compositorCycleToken,
		globals::state ? std::max(globals::state->frameCount, 1u) : 0u);
	const bool replacementPreMutation =
		current.state == VRRenderScaleTransitionState::Requested ||
		current.state == VRRenderScaleTransitionState::WaitingForSafePoint;
	// The retention flag is authoritative only while a replacement is queued.
	// Active contracts already publish their applied resources as stable.
	const bool stableResourcesAvailable =
		current.state == VRRenderScaleTransitionState::Active ||
		(replacementPreMutation && vrRenderScaleStableRuntimeProfileAuthoritative.load(
									   std::memory_order_acquire));
	if (!stableResourcesAvailable ||
		!IsVRRenderScaleStereoPresentationPacketCurrentLocked(
			a_packet,
			current) ||
		!HasMatchingVRStableResourceKey(current.stable) ||
		!HasExactVRRenderScaleStableStereoPresentation(
			current.stable,
			current.presentation,
			reinterpret_cast<uintptr_t>(a_packet.resources->device.get()),
			a_packet.resources->revision) ||
		a_packet.resources->intermediateGeneration !=
			current.stable.contractGeneration) {
		return false;
	}

	const bool stableInputLayout =
		sourceDesc.Width % 2u == 0 &&
		sourceDesc.Width / 2u == current.stable.renderEyeWidth &&
		sourceDesc.Height == current.stable.renderEyeHeight;
	const bool stableOutputLayout =
		sourceDesc.Width % 2u == 0 &&
		sourceDesc.Width / 2u == current.stable.displayEyeWidth &&
		sourceDesc.Height == current.stable.displayEyeHeight;
	if (!stableInputLayout && !stableOutputLayout)
		return false;

	for (const auto& eye : a_packet.resources->eyes) {
		if (eye.contractGeneration != current.stable.contractGeneration ||
			!eye.colorInput ||
			!eye.colorOutput ||
			eye.colorInputDesc.Format != sourceDesc.Format ||
			eye.colorInputDesc.ArraySize != 1 ||
			eye.colorInputDesc.MipLevels != 1 ||
			eye.colorInputDesc.SampleDesc.Count != 1 ||
			eye.colorInputDesc.Width < current.stable.renderEyeWidth ||
			eye.colorInputDesc.Height < current.stable.renderEyeHeight ||
			eye.colorOutputDesc.Format != sourceDesc.Format ||
			eye.colorOutputDesc.ArraySize != 1 ||
			eye.colorOutputDesc.MipLevels != 1 ||
			eye.colorOutputDesc.SampleDesc.Count != 1 ||
			eye.colorOutputDesc.Width != current.stable.displayEyeWidth ||
			eye.colorOutputDesc.Height != current.stable.displayEyeHeight) {
			return false;
		}
	}
	return true;
}

Upscaling::VRRenderScaleStereoPresentationPacket
Upscaling::CaptureVRRenderScaleStereoPresentationPacket(
	uint64_t a_compositorCycleToken) const
{
	if (!globals::game::isVR || a_compositorCycleToken == 0)
		return {};
	const auto controllerState =
		vrRenderScaleTransitionState.load(std::memory_order_acquire);
	const bool packetRequired =
		(controllerState != VRRenderScaleTransitionState::Idle &&
			controllerState != VRRenderScaleTransitionState::Active) ||
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire) != 0 ||
		IsVRRenderScaleModeLatched();
	if (!packetRequired) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationPacketFastSkips);
#endif
		return {};
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool captureTelemetryActive =
		IsVRRenderScaleCPUPerformanceTelemetryActive();
	if (captureTelemetryActive) {
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationPacketCaptures);
	}
	const auto queueWaitStart = captureTelemetryActive ?
	                                std::chrono::steady_clock::now() :
	                                std::chrono::steady_clock::time_point{};
#endif
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto queueHoldStart = captureTelemetryActive ?
	                                std::chrono::steady_clock::now() :
	                                std::chrono::steady_clock::time_point{};
	if (captureTelemetryActive) {
		const auto queueWaitNanoseconds = static_cast<uint64_t>(
			std::chrono::duration_cast<std::chrono::nanoseconds>(
				queueHoldStart - queueWaitStart)
				.count());
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationQueueWaitTotalNanoseconds,
			queueWaitNanoseconds);
		RecordVRRenderScaleCPUPerformanceMaximum(
			VRRenderScaleCPUPerformanceCounter::PresentationQueueWaitMaximumNanoseconds,
			queueWaitNanoseconds);
	}
	const auto recordQueueHold = ScopeExit([&]() {
		if (!captureTelemetryActive)
			return;
		const auto holdNanoseconds = static_cast<uint64_t>(
			std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now() - queueHoldStart)
				.count());
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationQueueHoldTotalNanoseconds,
			holdNanoseconds);
		RecordVRRenderScaleCPUPerformanceMaximum(
			VRRenderScaleCPUPerformanceCounter::PresentationQueueHoldMaximumNanoseconds,
			holdNanoseconds);
	});
#endif
	const uint32_t frame =
		globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	VRRenderScaleHotPresentationContract current{};
	{
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		current = CaptureVRRenderScaleHotPresentationContractLocked(
			a_compositorCycleToken,
			frame);
	}
	std::scoped_lock packetLock(
		vrRenderScaleStereoPresentationPacketMutex);
	if (vrRenderScaleStereoPresentationPacket.IsValid() &&
		IsVRRenderScaleStereoPresentationPacketCurrentLocked(
			vrRenderScaleStereoPresentationPacket,
			current)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationPacketCycleReuses);
#endif
		return vrRenderScaleStereoPresentationPacket;
	}

	VRRenderScaleStereoPresentationPacket packet{};
	packet.contract = current;
	packet.resources = vrRenderScaleStereoResourceLifetime;
	if (packet.IsValid() &&
		IsVRRenderScaleStereoPresentationPacketCurrentLocked(
			packet,
			current)) {
		vrRenderScaleStereoPresentationPacket = packet;
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationLifetimeReuses);
#endif
		return packet;
	}

	auto resources =
		std::make_shared<VRRenderScaleStereoResourceLifetime>();
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::PresentationLifetimeRebuilds);
#endif
	resources->revision =
		vrRenderScaleStereoResourceRevision.load(
			std::memory_order_acquire);
	resources->intermediateGeneration = vrIntermediateTextureGeneration;
	if (globals::d3d::device)
		resources->device.copy_from(globals::d3d::device);
	const auto retainCore = [](const eastl::unique_ptr<Texture2D>& a_texture,
								winrt::com_ptr<ID3D11Texture2D>& a_lifetime,
								D3D11_TEXTURE2D_DESC* a_desc = nullptr) {
		if (!a_texture || !a_texture->resource)
			return;
		a_lifetime = a_texture->resource;
		if (a_desc)
			*a_desc = a_texture->desc;
	};
	for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
		auto& eye = resources->eyes[eyeIndex];
		eye.contractGeneration = vrIntermediateTextureGeneration;
		retainCore(
			vrIntermediateColorIn[eyeIndex],
			eye.colorInput,
			&eye.colorInputDesc);
		retainCore(
			vrIntermediateColorOut[eyeIndex],
			eye.colorOutput,
			&eye.colorOutputDesc);
		retainCore(vrIntermediateDepth[eyeIndex], eye.depth);
		retainCore(vrIntermediateLinearDepth[eyeIndex], eye.linearDepth);
		retainCore(vrIntermediateMotionVectors[eyeIndex], eye.motionVectors);
		retainCore(vrIntermediateReactiveMask[eyeIndex], eye.reactiveMask);
		retainCore(vrIntermediateTransparencyMask[eyeIndex], eye.transparencyMask);
		retainCore(
			submitStageDLSSSharpenerTexture[eyeIndex],
			eye.dlssSharpener);
	}

	const auto retainAuxiliary = [&](const eastl::unique_ptr<Texture2D>& a_texture) {
		if (!a_texture || !a_texture->resource)
			return;
		assert(resources->auxiliaryLifetimeCount <
			   VRRenderScaleStereoResourceLifetime::kAuxiliaryLifetimeCapacity);
		if (resources->auxiliaryLifetimeCount <
			VRRenderScaleStereoResourceLifetime::kAuxiliaryLifetimeCapacity) {
			resources->auxiliaryLifetimes[resources->auxiliaryLifetimeCount++] =
				a_texture->resource;
		}
	};
	for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
		retainAuxiliary(foveatedCenterColorIn[eyeIndex]);
		retainAuxiliary(foveatedCenterColorOut[eyeIndex]);
		retainAuxiliary(neuralFullResolutionDepth[eyeIndex]);
		retainAuxiliary(neuralFullResolutionMotionVectors[eyeIndex]);
		retainAuxiliary(foveatedCenterDepth[eyeIndex]);
		retainAuxiliary(foveatedCenterMotionVectors[eyeIndex]);
		retainAuxiliary(foveatedCenterReactiveMask[eyeIndex]);
		retainAuxiliary(foveatedCenterTransparencyMask[eyeIndex]);
		peripheryHistory.Retain(eyeIndex, retainAuxiliary);
		retainAuxiliary(vrMenuDesktopEyePair[eyeIndex]);
		retainAuxiliary(vrMenuDesktopRetainedEyePair[eyeIndex]);
	}
	retainAuxiliary(vrMenuFinalCompositeLayer);
	retainAuxiliary(vrMenuCommittedCompositeLayer);
	retainAuxiliary(vrMapMenuUISupersampleColor);
	if (vrMapMenuUISupersampleDepth) {
		assert(resources->auxiliaryLifetimeCount <
			   VRRenderScaleStereoResourceLifetime::kAuxiliaryLifetimeCapacity);
		if (resources->auxiliaryLifetimeCount <
			VRRenderScaleStereoResourceLifetime::kAuxiliaryLifetimeCapacity) {
			resources->auxiliaryLifetimes[resources->auxiliaryLifetimeCount++] =
				vrMapMenuUISupersampleDepth;
		}
	}

	vrRenderScaleStereoResourceLifetime = resources;
	packet.resources = std::move(resources);
	vrRenderScaleStereoPresentationPacket = packet;
	return packet;
}

void Upscaling::InvalidateVRRenderScaleStereoPresentationPacket(
	bool a_releaseResources)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::PresentationPacketInvalidations);
#endif
	std::scoped_lock lock(
		vrRenderScaleStereoPresentationPacketMutex);
	vrRenderScaleStereoPresentationPacket = {};
	if (a_releaseResources) {
		vrRenderScaleStereoResourceLifetime.reset();
		vrRenderScaleStereoResourceRevision.fetch_add(
			1,
			std::memory_order_acq_rel);
	}
}

uint64_t Upscaling::GetVRNativeRestorePresentationGuardActiveEpoch() const
{
	if (!globals::game::isVR)
		return 0;

	std::scoped_lock lock(
		perfModeRenderTargetRecreateQueueMutex,
		vrRenderScaleTransitionControllerMutex);
	const uint64_t guardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	if (guardEpoch == 0)
		return 0;
	const auto& controller = vrRenderScaleTransitionController;
	const bool sameEpochRelatch =
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire) == guardEpoch &&
		(pendingPerfModeRenderTargetRecreate.load(
			 std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire));
	const bool awaitingAcceptedNativeStereo =
		controller.state ==
			VRRenderScaleTransitionState::Stabilizing &&
		controller.applied.valid &&
		!controller.applied.active &&
		controller.applied.transitionEpoch == guardEpoch;
	return controller.targetEpoch == guardEpoch &&
	               (sameEpochRelatch || awaitingAcceptedNativeStereo) ?
	           guardEpoch :
	           0;
}

void Upscaling::ClearVRNativeRestorePresentationWatchdog()
{
	const std::scoped_lock lock(
		vrNativeRestorePresentationWatchdogMutex);
	vrNativeRestorePresentationWatchdogEpoch = 0;
	vrNativeRestorePresentationLastRejectedCycle = 0;
	vrNativeRestorePresentationRecoveryCandidateCycle = 0;
	vrNativeRestorePresentationRejectedCycles = 0;
	vrNativeRestorePresentationLastRecoveryFrame = 0;
	vrNativeRestorePresentationRecoveryAttempts = 0;
}

void Upscaling::RecordVRNativeRestorePresentationRejection(
	uint64_t a_compositorCycleToken,
	uint64_t a_expectedGuardEpoch,
	const char* a_reason)
{
	if (!globals::game::isVR ||
		a_compositorCycleToken == 0 ||
		a_expectedGuardEpoch == 0) {
		return;
	}
	if (IsVRInitialLoadPresentationProtectionActive() ||
		IsVRPostLoadCompositorHoldActive() ||
		ShouldQuarantineVRPostLoadCompositorCycle(
			a_compositorCycleToken)) {
		// Post-load-owned black/unknown occupancy is an intentional lifecycle
		// decision, not evidence that native target recreation failed.
		ClearVRNativeRestorePresentationWatchdog();
		return;
	}

	const uint64_t guardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	if (guardEpoch != a_expectedGuardEpoch)
		return;
	const auto transition =
		GetVRRenderScaleTransitionSnapshot();
	const auto& applied = transition.applied;
	const auto* state = globals::state;
	if (transition.targetEpoch != guardEpoch) {
		return;
	}

	const uint32_t currentFrame =
		state ? std::max(state->frameCount, 1u) : 0u;
	const bool eligibleRejectedCycle =
		state &&
		transition.state == VRRenderScaleTransitionState::Stabilizing &&
		applied.valid &&
		!applied.active &&
		applied.transitionEpoch == guardEpoch &&
		transition.stateFrame != 0 &&
		currentFrame > transition.stateFrame &&
		HasCompletedVRWorldFrameAfterLatestLoad(state) &&
		state->lastWorldRenderFrame == currentFrame &&
		state->lastCompletedWorldRenderFrame == currentFrame &&
		!IsMainMenuContextActive() &&
		!IsLoadingMenuContextActive() &&
		// The CSX menu is an out-of-band in-scene overlay. It is suppressed while
		// this native candidate is validated, so keeping it logically open must
		// not prevent native restore from completing. Skyrim-rendered menus still
		// block validation because they can replace the scene submit candidate.
		!IsNonLoadingVRGameMenuPresentationContextActive() &&
		!IsSaveLoadTransitionContextActive(state) &&
		!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive() &&
		!ShouldQuarantineVRPostLoadCompositorCycle(
			a_compositorCycleToken) &&
		!ShouldDeferHMDClearMask() &&
		!state->pendingPostLoadRuntimeReset &&
		!postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
		!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
		!perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) &&
		!HasPendingVRUpscalingTransition() &&
		!IsSubmitStageDeviceLost() &&
		(!IsVendorUpscalingMethod(applied.method) ||
			!HasPendingVRVendorRuntimeReset(*this, applied.method)) &&
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) == 0 &&
		!HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this);

	bool recoveryScheduled = false;
	uint32_t rejectedCycles = 0;
	{
		const std::scoped_lock lock(
			vrNativeRestorePresentationWatchdogMutex);
		if (vrNativeRestorePresentationGuardEpoch.load(
				std::memory_order_acquire) !=
			a_expectedGuardEpoch) {
			return;
		}
		if (vrNativeRestorePresentationWatchdogEpoch != guardEpoch) {
			vrNativeRestorePresentationWatchdogEpoch = guardEpoch;
			vrNativeRestorePresentationLastRejectedCycle = 0;
			vrNativeRestorePresentationRecoveryCandidateCycle = 0;
			vrNativeRestorePresentationRejectedCycles = 0;
			vrNativeRestorePresentationLastRecoveryFrame = 0;
			vrNativeRestorePresentationRecoveryAttempts = 0;
		}
		if (!eligibleRejectedCycle) {
			vrNativeRestorePresentationLastRejectedCycle = 0;
			vrNativeRestorePresentationRejectedCycles = 0;
			return;
		}
		if (!VRVendorRelatchPolicy::
				CanScheduleNativeRestorePresentationRecovery(
					vrNativeRestorePresentationRecoveryAttempts,
					vrNativeRestorePresentationRecoveryCandidateCycle != 0,
					vrNativeRestorePresentationLastRejectedCycle ==
						a_compositorCycleToken)) {
			return;
		}

		const uint64_t previousCycle =
			vrNativeRestorePresentationLastRejectedCycle;
		const uint64_t maximumCycle =
			VRPresentationStretchTelemetryPolicy::kCompositorCycleTokenMaximum;
		const bool consecutiveCycle =
			previousCycle != 0 &&
			((previousCycle == maximumCycle &&
				 a_compositorCycleToken == 1u) ||
				a_compositorCycleToken == previousCycle + 1u);
		vrNativeRestorePresentationRejectedCycles =
			consecutiveCycle ?
				vrNativeRestorePresentationRejectedCycles + 1u :
				1u;
		vrNativeRestorePresentationLastRejectedCycle =
			a_compositorCycleToken;
		rejectedCycles =
			vrNativeRestorePresentationRejectedCycles;
		if (rejectedCycles <
			kVRNativeRestoreRejectedCyclesBeforeRecovery) {
			return;
		}

		const uint32_t lastRecoveryFrame =
			vrNativeRestorePresentationLastRecoveryFrame;
		if (lastRecoveryFrame != 0 &&
			currentFrame >= lastRecoveryFrame &&
			currentFrame - lastRecoveryFrame <
				kVRNativeRestoreRecoveryBackoffFrames) {
			vrNativeRestorePresentationLastRejectedCycle = 0;
			vrNativeRestorePresentationRejectedCycles = 0;
			return;
		}

		// Schedule at this cycle's boundary. Requesting immediately from one
		// eye would make the peer observe a different policy in the same
		// compositor cycle.
		vrNativeRestorePresentationRecoveryCandidateCycle =
			a_compositorCycleToken;
		recoveryScheduled = true;
	}

	if (recoveryScheduled) {
		logger::warn(
			"[VRRenderScale] Scheduled native presentation validation retry after {} rejected compositor cycles. epoch={} cycle={} reason={}",
			rejectedCycles,
			guardEpoch,
			a_compositorCycleToken,
			a_reason && *a_reason ? a_reason : "native presentation proof rejected");
	}
}

void Upscaling::ServiceVRNativeRestorePresentationRecovery(
	uint64_t a_compositorCycleToken)
{
	if (!globals::game::isVR ||
		a_compositorCycleToken == 0) {
		return;
	}
	const uint64_t guardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	if (guardEpoch == 0) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::NativeGuardFastSkips);
#endif
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::NativeGuardCandidates);
#endif
	if (IsVRInitialLoadPresentationProtectionActive() ||
		IsVRPostLoadCompositorHoldActive() ||
		ShouldQuarantineVRPostLoadCompositorCycle(
			a_compositorCycleToken)) {
		ClearVRNativeRestorePresentationWatchdog();
		return;
	}

	const uint32_t currentFrame =
		globals::state ?
			std::max(globals::state->frameCount, 1u) :
			0u;
	uint32_t recoveryAttempt = 0;
	{
		const std::scoped_lock lock(
			vrNativeRestorePresentationWatchdogMutex);
		const uint64_t candidateCycle =
			vrNativeRestorePresentationRecoveryCandidateCycle;
		const uint64_t maximumCycle =
			VRPresentationStretchTelemetryPolicy::kCompositorCycleTokenMaximum;
		const bool nextCycleReached =
			candidateCycle != 0 &&
			((candidateCycle == maximumCycle &&
				 a_compositorCycleToken == 1u) ||
				a_compositorCycleToken > candidateCycle);
		if (vrNativeRestorePresentationWatchdogEpoch != guardEpoch ||
			!nextCycleReached) {
			return;
		}

		vrNativeRestorePresentationRecoveryCandidateCycle = 0;
		vrNativeRestorePresentationLastRejectedCycle = 0;
		vrNativeRestorePresentationRejectedCycles = 0;
		vrNativeRestorePresentationLastRecoveryFrame = currentFrame;
		if (vrNativeRestorePresentationRecoveryAttempts !=
			std::numeric_limits<uint32_t>::max()) {
			++vrNativeRestorePresentationRecoveryAttempts;
		}
		recoveryAttempt =
			vrNativeRestorePresentationRecoveryAttempts;
	}

	const auto transition =
		GetVRRenderScaleTransitionSnapshot();
	if (transition.targetEpoch != guardEpoch) {
		ClearVRNativeRestorePresentationWatchdog();
		return;
	}
	const auto recoveryAction =
		VRVendorRelatchPolicy::
			SelectNativeRestorePresentationRecoveryAction(
				recoveryAttempt);
	if (recoveryAction ==
		VRVendorRelatchPolicy::
			NativeRestorePresentationRecoveryAction::PublishInactiveContractFailOpen) {
		// Candidate validation is presentation-only. Exhausting its bounded proof
		// budget must never mint a generation or re-enter physical target creation.
		// The guard already fails open at this boundary, so publish the exact applied
		// inactive contract in the same terminal action. Releasing only the guard
		// leaves the controller permanently Stabilizing and blocks every successor.
		const auto& applied = transition.applied;
		const auto* state = globals::state;
		bool physicalContractPublishable = false;
		if (state &&
			applied.valid &&
			!applied.active &&
			applied.transitionEpoch == guardEpoch &&
			applied.renderEyeWidth != 0 &&
			applied.renderEyeHeight != 0 &&
			applied.renderEyeWidth == applied.displayEyeWidth &&
			applied.renderEyeHeight == applied.displayEyeHeight &&
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_acquire) == 0 &&
			!IsSubmitStageDeviceLost() &&
			!pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) &&
			!perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire) &&
			!HasPendingVRUpscalingTransition() &&
			(!IsVendorUpscalingMethod(applied.method) ||
				!HasPendingVRVendorRuntimeReset(*this, applied.method))) {
			const float2 nativeSize{
				static_cast<float>(applied.displayEyeWidth * 2u),
				static_cast<float>(applied.displayEyeHeight)
			};
			const std::shared_lock recreateReadLock(
				Hooks::GetRenderTargetRecreationMutex());
			physicalContractPublishable =
				!pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire) &&
				!perfModeRenderTargetRecreateInProgress.load(
					std::memory_order_acquire) &&
				IsVRRenderScalePhysicalTargetProfilePublishableLocked(
					state,
					nativeSize,
					nativeSize);
		}
		bool stableReady =
			physicalContractPublishable &&
			PublishVRRenderScaleTransitionStable(
				applied.transitionEpoch,
				applied.contractGeneration,
				applied.method);
		if (!stableReady && physicalContractPublishable) {
			const auto current = GetVRRenderScaleTransitionSnapshot();
			stableReady =
				current.state == VRRenderScaleTransitionState::Active &&
				current.stable.valid &&
				!current.stable.active &&
				current.stable.transitionEpoch == guardEpoch &&
				current.stable.contractGeneration ==
					applied.contractGeneration &&
				current.stable.method == applied.method;
		}
		if (!stableReady) {
			logger::error(
				"[VRRenderScale] Native presentation validation exhausted {} bounded attempt(s), but the inactive physical contract was not publishable; retaining guard ownership for exact recovery. epoch={} state={} appliedValid={} appliedActive={} generation={} render={}x{} display={}x{} physicalEpoch={} physicalPublishable={} deviceLost={}.",
				recoveryAttempt,
				guardEpoch,
				GetVRRenderScaleTransitionStateName(transition.state),
				BoolText(applied.valid),
				BoolText(applied.active),
				applied.contractGeneration,
				applied.renderEyeWidth,
				applied.renderEyeHeight,
				applied.displayEyeWidth,
				applied.displayEyeHeight,
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire),
				BoolText(physicalContractPublishable),
				BoolText(IsSubmitStageDeviceLost()));
			return;
		}
		uint64_t expectedGuardEpoch = guardEpoch;
		const bool released =
			vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
				expectedGuardEpoch,
				0,
				std::memory_order_acq_rel,
				std::memory_order_acquire);
		ClearVRNativeRestorePresentationWatchdog();
		(void)TryRetireVRRenderScalePostMutationSerialization(guardEpoch);
		CompleteVRRenderScaleInfoTransition(
			guardEpoch,
			"bounded native presentation fail-open",
			false,
			applied.method,
			{ static_cast<float>(applied.displayEyeWidth * 2u),
				static_cast<float>(applied.displayEyeHeight) },
			{ static_cast<float>(applied.renderEyeWidth * 2u),
				static_cast<float>(applied.renderEyeHeight) });
		logger::warn(
			"[VRRenderScale] Native presentation validation exhausted {} bounded attempt(s); published the coherent inactive contract and released presentation guard={} epoch={} without physical relatch.",
			recoveryAttempt,
			BoolText(released),
			guardEpoch);
		return;
	}
	if (recoveryAction !=
		VRVendorRelatchPolicy::
			NativeRestorePresentationRecoveryAction::RetryPresentationValidation) {
		ClearVRNativeRestorePresentationWatchdog();
		return;
	}
	logger::warn(
		"[VRRenderScale] Retrying native presentation validation without physical relatch. epoch={} attempt={} cycle={}",
		guardEpoch,
		recoveryAttempt,
		a_compositorCycleToken);
}

bool Upscaling::PrepareVRNativeRestorePresentationObservation(
	vr::EVREye a_eye,
	uint64_t a_compositorCycleToken,
	const vr::Texture_t* a_inputTexture,
	const vr::VRTextureBounds_t* a_inputBounds,
	VRRenderScalePresentationObservation& a_presentationObservation) const
{
	a_presentationObservation = {};
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto reject = [&](VRNativeRestorePreparationReject a_reason) {
		vrNativeRestorePreparationRejectMask.store(
			static_cast<uint64_t>(a_reason),
			std::memory_order_release);
		vrNativeRestorePreparationRejectFrame.store(
			globals::state ? globals::state->frameCount : 0,
			std::memory_order_release);
		vrNativeRestorePreparationRejectCycle.store(
			a_compositorCycleToken,
			std::memory_order_release);
		return false;
	};
#else
	const auto reject = [](auto) { return false; };
#endif
	if (!globals::game::isVR ||
		a_compositorCycleToken == 0 ||
		(a_eye != vr::Eye_Left && a_eye != vr::Eye_Right) ||
		!a_inputTexture ||
		!a_inputTexture->handle ||
		a_inputTexture->eType != vr::TextureType_DirectX ||
		IsSubmitStageDeviceLost()) {
		return reject(VRNativeRestorePreparationReject::InvalidInput);
	}

	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto& applied = transition.applied;
	const auto& stable = transition.stable;
	const auto* state = globals::state;
	const uint32_t currentFrame = state ? std::max(state->frameCount, 1u) : 0u;
	const bool stabilizingInactiveContract =
		transition.state == VRRenderScaleTransitionState::Stabilizing;
	const bool activeInactiveContract =
		transition.state == VRRenderScaleTransitionState::Active &&
		stable.valid &&
		!stable.active &&
		stable.transitionEpoch == applied.transitionEpoch &&
		stable.contractGeneration == applied.contractGeneration &&
		stable.method == applied.method &&
		stable.renderEyeWidth == applied.renderEyeWidth &&
		stable.renderEyeHeight == applied.renderEyeHeight &&
		stable.displayEyeWidth == applied.displayEyeWidth &&
		stable.displayEyeHeight == applied.displayEyeHeight;
	if (!state ||
		(!stabilizingInactiveContract && !activeInactiveContract) ||
		!applied.valid ||
		applied.active ||
		applied.transitionEpoch == 0 ||
		transition.targetEpoch != applied.transitionEpoch ||
		applied.displayEyeWidth == 0 ||
		applied.displayEyeHeight == 0 ||
		applied.renderEyeWidth != applied.displayEyeWidth ||
		applied.renderEyeHeight != applied.displayEyeHeight ||
		IsVRRenderScaleModeLatched()) {
		return reject(VRNativeRestorePreparationReject::TransitionOwnership);
	}
	if (transition.stateFrame == 0 ||
		currentFrame <= transition.stateFrame ||
		!HasCompletedVRWorldFrameAfterLatestLoad(state) ||
		state->lastWorldRenderFrame != currentFrame ||
		state->lastCompletedWorldRenderFrame != currentFrame) {
		return reject(VRNativeRestorePreparationReject::FrameNotReady);
	}
	if (
		IsMainMenuContextActive() ||
		IsLoadingMenuContextActive() ||
		IsNonLoadingVRGameMenuPresentationContextActive() ||
		state->IsEngineSaveLoadActivityActive() ||
		// The protected hold itself keeps physical mask handoff marked active while
		// Stabilizing. The exact full-size native candidate is the evidence that
		// completes that handoff, so only non-stabilizing observations must wait for
		// the broader mask-repair predicate to clear first.
		(ShouldDeferVRLoadingPresentationMaskRepair(*this, state) &&
			!stabilizingInactiveContract) ||
		state->pendingPostLoadRuntimeReset ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire)) {
		return reject(VRNativeRestorePreparationReject::MenuOrLoadContext);
	}
	if (
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		HasPendingVRUpscalingTransition()) {
		return reject(VRNativeRestorePreparationReject::RelatchPending);
	}
	if (IsVendorUpscalingMethod(applied.method) &&
		HasPendingVRVendorRuntimeReset(*this, applied.method)) {
		return reject(VRNativeRestorePreparationReject::VendorResetPending);
	}
	if (
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this)) {
		return reject(VRNativeRestorePreparationReject::StabilizerPending);
	}

	// Submit proves the plan used by rendering, so it must not rebuild a stale plan.
	const auto nativePlanKey = GetNativeResolutionPlanKey(GetGuardedNativeStabilizationProfile());
	if (!submitSource.Completed(state->frameCount, nativePlanKey))
		return reject(VRNativeRestorePreparationReject::ResolutionPlan);
	if (nativePlanKey != GetRuntimeResolutionPlan().nativeStabilization ||
		(nativePlanKey.epoch != 0 &&
			(nativePlanKey.epoch != applied.transitionEpoch ||
				nativePlanKey.generation != applied.contractGeneration))) {
		return reject(VRNativeRestorePreparationReject::ResolutionPlan);
	}

	const float2 nativeSize{
		static_cast<float>(applied.displayEyeWidth * 2u),
		static_cast<float>(applied.displayEyeHeight)
	};
	const std::shared_lock recreateReadLock(
		Hooks::GetRenderTargetRecreationMutex());
	if (IsSubmitStageDeviceLost() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		!IsVRRenderScalePhysicalTargetProfilePublishableLocked(
			state,
			nativeSize,
			nativeSize)) {
		return reject(VRNativeRestorePreparationReject::PhysicalTargets);
	}

	auto* sourceTexture =
		static_cast<ID3D11Texture2D*>(a_inputTexture->handle);
	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);
	const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
	const auto& resolutionPlan = GetRuntimeResolutionPlan();
	const bool nativeRuntimePlanExact =
		!resolutionPlan.vendorMethod &&
		resolutionPlan.owner == ResolutionOwner::Native &&
		ClampPositiveDimension(
			resolutionPlan.engineRenderSize.x) == sourceDesc.Width &&
		ClampPositiveDimension(
			resolutionPlan.engineRenderSize.y) == sourceDesc.Height;
	const bool fixedVendorRuntimePlanExact =
		IsVendorUpscalingMethod(applied.method) &&
		resolutionPlan.vendorMethod &&
		IsVRFixedVendorResolutionPlanOwnerExact(
			resolutionPlan,
			applied.method);
	const bool nativeSource =
		IsVRNativeEngineOutputSubmitTexture(sourceTexture);
	const bool fixedVendorSource =
		fixedVendorRuntimePlanExact &&
		IsVRFixedVendorOutputSubmitTexture(*this, sourceTexture);
	const bool fixedVendorEvaluationComplete =
		!fixedVendorRuntimePlanExact ||
		vrMainPassVendorDispatchCompletedFrame.load(
			std::memory_order_acquire) == currentFrame;
	const bool exactPresentationSource =
		(nativeRuntimePlanExact && nativeSource) ||
		(fixedVendorSource && fixedVendorEvaluationComplete);
	const bool exactPhysicalNativeContinuity =
		sourceDesc.ArraySize == 1 &&
		sourceDesc.MipLevels == 1 &&
		sourceDesc.SampleDesc.Count == 1 &&
		sourceDesc.Width == applied.displayEyeWidth * 2u &&
		sourceDesc.Height == applied.displayEyeHeight &&
		!resolutionPlan.menuContextActive &&
		!resolutionPlan.knownMenuContextActive &&
		!resolutionPlan.loadingMenuActive &&
		!resolutionPlan.perfModeRestartRequired &&
		ClampPositiveDimension(resolutionPlan.finalOutputSize.x) ==
			sourceDesc.Width &&
		ClampPositiveDimension(resolutionPlan.finalOutputSize.y) ==
			sourceDesc.Height &&
		exactPresentationSource &&
		InputBoundsMatchCombinedStereoEye(a_inputBounds, eyeIndex);
	const bool targetUsesVendorEvaluation = IsVendorUpscalingMethod(applied.method);
	const bool exactRuntimeContract =
		GetRuntimeUpscaleMethod() == applied.method &&
		GetConfiguredUpscaleMethodForTransition() == applied.method &&
		(targetUsesVendorEvaluation ? fixedVendorRuntimePlanExact : nativeRuntimePlanExact);
	const bool exactNativeCandidate =
		VRVendorRelatchPolicy::CanAcceptNativeRestorePresentation({
			.targetUsesVendorEvaluation = targetUsesVendorEvaluation,
			.exactPhysicalNativeContinuity =
				exactPhysicalNativeContinuity,
			.exactRuntimeContract = exactRuntimeContract,
		});
	if (!nativeRuntimePlanExact && !fixedVendorRuntimePlanExact)
		return reject(VRNativeRestorePreparationReject::ResolutionPlan);
	if (!nativeSource && !fixedVendorSource)
		return reject(VRNativeRestorePreparationReject::SourceIdentity);
	if (!fixedVendorEvaluationComplete)
		return reject(VRNativeRestorePreparationReject::VendorDispatchFrame);
	if (!exactPhysicalNativeContinuity)
		return reject(VRNativeRestorePreparationReject::TextureLayout);
	if (!exactNativeCandidate)
		return reject(VRNativeRestorePreparationReject::RuntimeContract);

	VRRenderScaleBackendKind vendorBackend =
		VRRenderScaleBackendKind::None;
	uint64_t vendorDispatchSerial = 0;
	bool vendorRuntimeFallback = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (fixedVendorRuntimePlanExact) {
		if (applied.method == UpscaleMethod::kDLSS) {
			if (!streamline.IsDLSSRuntimeReady() ||
				!streamline.HasCompleteVRDLSSViewportResources()) {
				return false;
			}
			vendorBackend = VRRenderScaleBackendKind::DLSS;
		} else if (applied.method == UpscaleMethod::kFSR) {
			const auto dispatch =
				fidelityFX.GetRuntimeUpscalerDispatchSnapshotForRenderThread();
			const auto observedBackend =
				GetVRRenderScaleBackendFromFSRDispatchPath(dispatch.path);
			if (dispatch.valid && dispatch.frame == currentFrame &&
				dispatch.serial != 0 &&
				fidelityFX.IsRuntimeUpscalerDispatchProofUsable(dispatch.path) &&
				observedBackend != VRRenderScaleBackendKind::None) {
				vendorBackend = observedBackend;
				vendorDispatchSerial = dispatch.serial;
				vendorRuntimeFallback =
					dispatch.path ==
					FidelityFX::RuntimeUpscalerFramePath::kHostFsr31Fallback;
			}
		}
	}
#endif

	a_presentationObservation.valid = true;
	a_presentationObservation.path =
		VRRenderScalePresentationPath::NativeOriginal;
	a_presentationObservation.eyeIndex = eyeIndex;
	a_presentationObservation.frame = currentFrame;
	a_presentationObservation.compositorCycleToken =
		a_compositorCycleToken;
	a_presentationObservation.transitionEpoch =
		applied.transitionEpoch;
	a_presentationObservation.contractGeneration =
		applied.contractGeneration;
	a_presentationObservation.method = applied.method;
	a_presentationObservation.inputWidth = applied.displayEyeWidth;
	a_presentationObservation.inputHeight = applied.displayEyeHeight;
	a_presentationObservation.expectedInputWidth =
		applied.displayEyeWidth;
	a_presentationObservation.expectedInputHeight =
		applied.displayEyeHeight;
	a_presentationObservation.outputWidth = applied.displayEyeWidth;
	a_presentationObservation.outputHeight = applied.displayEyeHeight;
	a_presentationObservation.vendorBackend = vendorBackend;
	a_presentationObservation.vendorDispatchFrame =
		fixedVendorRuntimePlanExact ? currentFrame : 0u;
	a_presentationObservation.vendorDispatchSerial =
		vendorDispatchSerial;
	a_presentationObservation.vendorRuntimeFallback =
		vendorRuntimeFallback;
#ifdef DEVBENCH_BRIDGE_ENABLED
	vrNativeRestorePreparationRejectMask.store(0, std::memory_order_release);
	vrNativeRestorePreparationRejectFrame.store(currentFrame, std::memory_order_release);
	vrNativeRestorePreparationRejectCycle.store(
		a_compositorCycleToken,
		std::memory_order_release);
#endif
	return true;
}

bool Upscaling::RecordVRNativeRestorePresentationObservationIfUnprotected(
	const VRRenderScalePresentationObservation& a_observation,
	const VRRenderScaleStereoPresentationPacket* a_packet)
{
	if (!globals::game::isVR ||
		!a_observation.valid ||
		a_observation.path !=
			VRRenderScalePresentationPath::NativeOriginal ||
		a_observation.compositorCycleToken == 0 ||
		a_observation.transitionEpoch == 0) {
		return false;
	}

	std::unique_lock packetCommitLock(
		perfModeRenderTargetRecreateQueueMutex,
		std::defer_lock);
	std::unique_lock packetStateLock(
		vrRenderScaleStereoPresentationPacketMutex,
		std::defer_lock);
	if (a_packet) {
		packetCommitLock.lock();
		packetStateLock.lock();
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		const auto current =
			CaptureVRRenderScaleHotPresentationContractLocked(
				a_observation.compositorCycleToken,
				std::max(a_observation.frame, 1u));
		const bool packetCurrent =
			IsVRRenderScaleStereoPresentationPacketCurrentLocked(
				*a_packet,
				current);
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PresentationCommitValidations);
		RecordVRRenderScaleCPUPerformanceCounter(
			packetCurrent ?
				VRRenderScaleCPUPerformanceCounter::PresentationCommitAccepts :
				VRRenderScaleCPUPerformanceCounter::PresentationCommitRejects);
#endif
		if (!packetCurrent) {
			return false;
		}
	}
	// Arm/reset/quarantine all publish under this mutex. Keep the final
	// lifecycle validation and native-stability publication in the same
	// critical section so a load hold cannot appear in between them.
	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	if (vrInitialLoadPresentationProtectionActive.load(
			std::memory_order_acquire) ||
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(
				std::memory_order_acquire)) !=
			VRPostLoadCompositorHoldState::Idle ||
		ShouldQuarantineVRPostLoadCompositorCycle(
			a_observation.compositorCycleToken) ||
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire) !=
			a_observation.transitionEpoch) {
		return false;
	}

	RecordVRRenderScalePresentationObservation(
		a_observation,
		true,
		a_packet);
	return true;
}

void Upscaling::RecordVRRenderScalePresentationObservation(
	const VRRenderScalePresentationObservation& a_observation,
	bool a_compositorHoldLockOwned,
	const VRRenderScaleStereoPresentationPacket* a_packet)
{
	if (!globals::game::isVR ||
		!a_observation.valid ||
		a_observation.eyeIndex >= 2 ||
		a_observation.path == VRRenderScalePresentationPath::Unknown) {
		return;
	}
	std::unique_lock packetCommitLock(
		perfModeRenderTargetRecreateQueueMutex,
		std::defer_lock);
	if (a_packet)
		packetCommitLock.lock();
	std::unique_lock packetStateLock(
		vrRenderScaleStereoPresentationPacketMutex,
		std::defer_lock);
	if (a_packet)
		packetStateLock.lock();

	if (a_observation.retainedNeuralPair) {
		const uint32_t eyeIndex = a_observation.eyeIndex;
		const auto* retainedOutput =
			submitStageNeuralStereoState.Output(eyeIndex);
		if (submitStageNeuralStereoState.OutputsReady() &&
			a_observation.retainedNeuralCompositorCycleToken != 0 &&
			submitStageNeuralStereoState.compositorCycle ==
				a_observation.retainedNeuralCompositorCycleToken &&
			std::max(submitStageNeuralStereoState.frame, 1u) ==
				a_observation.frame &&
			submitStageNeuralStereoState.generation ==
				a_observation.contractGeneration &&
			submitStageNeuralStereoState.settingsKey ==
				a_observation.retainedNeuralSettingsKey &&
			NeuralRendering::MatchesSubmitStereoSourceProof(
				submitStageNeuralStereoState.submitSourceProof,
				a_observation.retainedNeuralSubmitSourceProof) &&
			retainedOutput && retainedOutput->resource &&
			retainedOutput->desc.Width == a_observation.outputWidth &&
			retainedOutput->desc.Height == a_observation.outputHeight) {
			// This callback is reached only after OpenVR accepted the exact output.
			submitStageNeuralStereoState.presentedEyeMask |= 1u << eyeIndex;
		}
	}

	bool pathChanged = false;
	VRRenderScalePresentationEyeSnapshot published{};
	VRRenderScaleHotPresentationContract transition{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& controller = vrRenderScaleTransitionController;
		if (a_packet) {
			const auto current =
				CaptureVRRenderScaleHotPresentationContractLocked(
					a_observation.compositorCycleToken,
					std::max(a_observation.frame, 1u));
			const bool packetCurrent =
				IsVRRenderScaleStereoPresentationPacketCurrentLocked(
					*a_packet,
					current);
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::PresentationCommitValidations);
			RecordVRRenderScaleCPUPerformanceCounter(
				packetCurrent ?
					VRRenderScaleCPUPerformanceCounter::PresentationCommitAccepts :
					VRRenderScaleCPUPerformanceCounter::PresentationCommitRejects);
#endif
			if (!packetCurrent) {
				return;
			}
		}
		auto& presentation = controller.presentation;
		auto& eye = presentation.eyes[a_observation.eyeIndex];
		const auto previous = eye;
		const uint32_t frame = std::max(a_observation.frame, 1u);
		const uintptr_t deviceIdentity =
			a_packet && a_packet->resources ?
				reinterpret_cast<uintptr_t>(a_packet->resources->device.get()) :
				0;
		const uint64_t resourceRevision =
			a_packet && a_packet->resources ?
				a_packet->resources->revision :
				0;
		const bool sameContract =
			previous.valid &&
			previous.path == a_observation.path &&
			previous.transitionEpoch == a_observation.transitionEpoch &&
			previous.contractGeneration == a_observation.contractGeneration &&
			previous.method == a_observation.method &&
			previous.inputWidth == a_observation.inputWidth &&
			previous.inputHeight == a_observation.inputHeight &&
			previous.expectedInputWidth == a_observation.expectedInputWidth &&
			previous.expectedInputHeight == a_observation.expectedInputHeight &&
			previous.outputWidth == a_observation.outputWidth &&
			previous.outputHeight == a_observation.outputHeight &&
			previous.vendorBackend == a_observation.vendorBackend &&
			previous.vendorRuntimeFallback == a_observation.vendorRuntimeFallback &&
			previous.deviceIdentity == deviceIdentity &&
			previous.resourceRevision == resourceRevision;
		const bool duplicate =
			sameContract &&
			previous.vendorDispatchFrame == a_observation.vendorDispatchFrame &&
			previous.vendorDispatchSerial == a_observation.vendorDispatchSerial &&
			previous.frame == frame &&
			previous.compositorCycleToken == a_observation.compositorCycleToken &&
			previous.loadingOrMenuContext == a_observation.loadingOrMenuContext &&
			previous.transitionCooldown == a_observation.transitionCooldown;
		const bool consecutive =
			sameContract &&
			frame == previous.frame + 1u;

		eye.valid = true;
		eye.path = a_observation.path;
		eye.frame = frame;
		eye.compositorCycleToken = a_observation.compositorCycleToken;
		eye.transitionEpoch = a_observation.transitionEpoch;
		eye.contractGeneration = a_observation.contractGeneration;
		eye.method = a_observation.method;
		eye.inputWidth = a_observation.inputWidth;
		eye.inputHeight = a_observation.inputHeight;
		eye.expectedInputWidth = a_observation.expectedInputWidth;
		eye.expectedInputHeight = a_observation.expectedInputHeight;
		eye.outputWidth = a_observation.outputWidth;
		eye.outputHeight = a_observation.outputHeight;
		eye.vendorBackend = a_observation.vendorBackend;
		eye.vendorDispatchFrame = a_observation.vendorDispatchFrame;
		eye.vendorDispatchSerial = a_observation.vendorDispatchSerial;
		eye.vendorRuntimeFallback = a_observation.vendorRuntimeFallback;
		eye.deviceIdentity = deviceIdentity;
		eye.resourceRevision = resourceRevision;
		eye.consecutiveFrames = duplicate ? previous.consecutiveFrames :
		                        consecutive ?
		                                    (previous.consecutiveFrames == std::numeric_limits<uint32_t>::max() ? previous.consecutiveFrames : previous.consecutiveFrames + 1u) :
		                                    1u;
		eye.loadingOrMenuContext = a_observation.loadingOrMenuContext;
		eye.transitionCooldown = a_observation.transitionCooldown;
		pathChanged = !previous.valid || previous.path != eye.path;

		if (!duplicate) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			const auto increment = [](uint64_t& a_counter) {
				if (a_counter != std::numeric_limits<uint64_t>::max())
					++a_counter;
			};
#endif
			switch (eye.path) {
			case VRRenderScalePresentationPath::VendorEvaluated:
#ifdef DEVBENCH_BRIDGE_ENABLED
				increment(presentation.vendorEvaluatedEyeObservations);
#endif
				break;
			case VRRenderScalePresentationPath::NativeOriginal:
				presentation.consecutiveBothEyesVendorFrames = 0;
				break;
			case VRRenderScalePresentationPath::ValidatedPresentationHold:
#ifdef DEVBENCH_BRIDGE_ENABLED
				increment(presentation.validatedPresentationHoldEyeObservations);
#endif
				presentation.consecutiveBothEyesVendorFrames = 0;
				break;
			case VRRenderScalePresentationPath::PresentationStretch:
#ifdef DEVBENCH_BRIDGE_ENABLED
				increment(presentation.presentationStretchEyeObservations);
				presentation.maximumConsecutivePresentationStretchFrames = std::max(
					presentation.maximumConsecutivePresentationStretchFrames,
					eye.consecutiveFrames);
#endif
				presentation.lastFallbackFrame = frame;
				presentation.consecutiveBothEyesVendorFrames = 0;
				break;
			case VRRenderScalePresentationPath::VendorFailureStretch:
#ifdef DEVBENCH_BRIDGE_ENABLED
				increment(presentation.vendorFailureStretchEyeObservations);
#endif
				presentation.lastFallbackFrame = frame;
				presentation.consecutiveBothEyesVendorFrames = 0;
				break;
			case VRRenderScalePresentationPath::BoundsMismatchOriginalFallback:
#ifdef DEVBENCH_BRIDGE_ENABLED
				increment(presentation.boundsMismatchOriginalFallbackEyeObservations);
#endif
				presentation.lastFallbackFrame = frame;
				presentation.consecutiveBothEyesVendorFrames = 0;
				break;
			default:
				break;
			}

#ifdef DEVBENCH_BRIDGE_ENABLED
			const uint64_t presentationQpc =
				QueryVRRenderScalePresentationQpc();
			const VRPresentationStretchTelemetryPolicy::Observation
				stretchObservation{
					.kind =
						GetVRRenderScalePresentationStretchObservationKind(
							eye.path),
					.eyeIndex = a_observation.eyeIndex,
					.frame = frame,
					.compositorCycleToken =
						a_observation.compositorCycleToken,
					.qpc = presentationQpc,
					.transitionEpoch = a_observation.transitionEpoch,
					.stretchReason = a_observation.stretchReason,
				};
			VRPresentationStretchTelemetryPolicy::Observe(
				vrRenderScalePresentationStretchLifetimeTelemetry,
				stretchObservation);
			if (vrRenderScaleStressSessionActive.load(
					std::memory_order_acquire)) {
				VRPresentationStretchTelemetryPolicy::Observe(
					vrRenderScalePresentationStretchSessionTelemetry,
					stretchObservation);
			}
			PublishVRRenderScalePresentationStretchTelemetry(
				presentation,
				VRPresentationStretchTelemetryPolicy::Inspect(
					vrRenderScalePresentationStretchLifetimeTelemetry,
					presentationQpc),
				GetVRRenderScalePresentationQpcFrequency());
#endif
		}

		const auto& left = presentation.eyes[0];
		const auto& right = presentation.eyes[1];
		if (left.valid && right.valid &&
			left.path == VRRenderScalePresentationPath::VendorEvaluated &&
			right.path == VRRenderScalePresentationPath::VendorEvaluated &&
			left.compositorCycleToken != 0 &&
			left.compositorCycleToken == right.compositorCycleToken &&
			left.frame == right.frame &&
			left.compositorCycleToken != presentation.lastBothEyesVendorCycle) {
			const bool consecutiveBothEyes =
				presentation.lastBothEyesVendorCycle != 0 &&
				left.compositorCycleToken == presentation.lastBothEyesVendorCycle + 1u;
			presentation.consecutiveBothEyesVendorFrames = consecutiveBothEyes ?
			                                                   (presentation.consecutiveBothEyesVendorFrames == std::numeric_limits<uint32_t>::max() ?
																	   presentation.consecutiveBothEyesVendorFrames :
																	   presentation.consecutiveBothEyesVendorFrames + 1u) :
			                                                   1u;
			presentation.lastBothEyesVendorFrame = left.frame;
			presentation.lastBothEyesVendorCycle = left.compositorCycleToken;
		}
		const bool coherentVendorPair =
			left.valid && right.valid && left.path == right.path &&
			(left.path == VRRenderScalePresentationPath::VendorEvaluated ||
				left.path == VRRenderScalePresentationPath::NativeOriginal) &&
			left.frame == right.frame && left.compositorCycleToken != 0 &&
			left.compositorCycleToken == right.compositorCycleToken &&
			left.transitionEpoch == right.transitionEpoch &&
			left.contractGeneration == right.contractGeneration &&
			left.method == right.method &&
			left.inputWidth == right.inputWidth && left.inputHeight == right.inputHeight &&
			left.expectedInputWidth == right.expectedInputWidth && left.expectedInputHeight == right.expectedInputHeight &&
			left.outputWidth == right.outputWidth && left.outputHeight == right.outputHeight &&
			left.vendorBackend == right.vendorBackend &&
			left.deviceIdentity != 0 &&
			left.deviceIdentity == right.deviceIdentity &&
			left.resourceRevision != 0 &&
			left.resourceRevision == right.resourceRevision;
		// Release observations omit DevBench backend labels; accepted stereo
		// presentation and resource identity still prove menu continuity.
		if (coherentVendorPair && left.path == VRRenderScalePresentationPath::VendorEvaluated) {
			const VRRenderScaleStereoPresentationProof proof{
				.transitionEpoch = left.transitionEpoch,
				.deviceIdentity = left.deviceIdentity,
				.resourceRevision = left.resourceRevision,
				.contractGeneration = left.contractGeneration,
				.method = left.method,
				.inputWidth = left.inputWidth,
				.inputHeight = left.inputHeight,
				.outputWidth = left.outputWidth,
				.outputHeight = left.outputHeight,
				.valid = left.frame != 0 && left.inputWidth == left.expectedInputWidth &&
				         left.inputHeight == left.expectedInputHeight,
			};
			if (presentation.lastVendorStereoProof != proof)
				presentation.lastVendorStereoProof = proof;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (coherentVendorPair && left.vendorBackend != VRRenderScaleBackendKind::None)
			presentation.lastCoherentVendorEyes = presentation.eyes;
#endif

		published = eye;
		++controller.revision;
		transition = CaptureVRRenderScaleHotPresentationContractLocked(
			a_observation.compositorCycleToken,
			frame);
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	VRRenderScaleDevBenchBridge::RecordPresentationAuditObservation({
		.valid = true,
		.eyeIndex = a_observation.eyeIndex,
		.frame = published.frame,
		.compositorCycleToken = published.compositorCycleToken,
		.transitionEpoch = published.transitionEpoch,
		.contractGeneration = published.contractGeneration,
		.method = static_cast<uint32_t>(published.method),
		.backend = static_cast<uint32_t>(published.vendorBackend),
		.vendorDispatchFrame = published.vendorDispatchFrame,
		.vendorDispatchSerial = published.vendorDispatchSerial,
		.vendorRuntimeFallback = published.vendorRuntimeFallback,
		.path = static_cast<uint32_t>(published.path),
		.deviceIdentity = published.deviceIdentity,
		.resourceRevision = published.resourceRevision,
		.renderWidth = published.inputWidth,
		.renderHeight = published.inputHeight,
		.displayWidth = published.outputWidth,
		.displayHeight = published.outputHeight,
		.loadingOrMenuContext = published.loadingOrMenuContext,
		.transitionCooldown = published.transitionCooldown,
		.submitted = true,
	});
#endif

	if (pathChanged && ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Presentation] eye={} path={} frame={} compositorCycle={} epoch={} generation={} method={} input={}x{} expected={}x{} output={}x{} vendorBackend={} vendorDispatchFrame={} vendorDispatchSerial={} runtimeFallback={} loadingOrMenu={} cooldown={}",
			a_observation.eyeIndex,
			GetVRRenderScalePresentationPathName(published.path),
			published.frame,
			published.compositorCycleToken,
			published.transitionEpoch,
			published.contractGeneration,
			magic_enum::enum_name(published.method),
			published.inputWidth,
			published.inputHeight,
			published.expectedInputWidth,
			published.expectedInputHeight,
			published.outputWidth,
			published.outputHeight,
			magic_enum::enum_name(published.vendorBackend),
			published.vendorDispatchFrame,
			published.vendorDispatchSerial,
			BoolText(published.vendorRuntimeFallback),
			BoolText(published.loadingOrMenuContext),
			BoolText(published.transitionCooldown));
	}

	if ((a_observation.path != VRRenderScalePresentationPath::VendorEvaluated &&
			a_observation.path != VRRenderScalePresentationPath::NativeOriginal) ||
		a_observation.compositorCycleToken == 0) {
		return;
	}

	const auto& left = transition.presentation.eyes[0];
	const auto& right = transition.presentation.eyes[1];
	const auto& applied = transition.applied;
	const auto& boot = perfMode.GetBootSnapshot();
	const auto* state = globals::state;
	const bool bootContractActive =
		boot.valid && boot.active;
	const bool activeBootMatchesApplied =
		bootContractActive &&
		boot.renderScaleEnabled &&
		boot.perfModeEnabled &&
		boot.method == applied.method &&
		ClampQualityModeUInt(boot.qualityMode) ==
			ClampQualityModeUInt(applied.qualityMode) &&
		boot.generation == applied.contractGeneration;
	const bool vendorPresentationContractAdmitted =
		VRVendorRelatchPolicy::CanStabilizeVendorPresentationContract({
			.appliedProfileValid = applied.valid,
			.vendorMethodSelected =
				IsVendorUpscalingMethod(applied.method),
			.appliedProfileActive = applied.active,
			.bootContractActive = bootContractActive,
			.activeBootMatchesApplied = activeBootMatchesApplied,
			.nativeDimensionsMatch =
				applied.renderEyeWidth == applied.displayEyeWidth &&
				applied.renderEyeHeight == applied.displayEyeHeight,
		});
	const bool acceptedStereoVendorCycle =
		a_observation.path == VRRenderScalePresentationPath::VendorEvaluated &&
		transition.state == VRRenderScaleTransitionState::Stabilizing &&
		applied.valid &&
		applied.transitionEpoch != 0 &&
		transition.targetEpoch == applied.transitionEpoch &&
		vendorPresentationContractAdmitted &&
		left.valid &&
		right.valid &&
		left.path == VRRenderScalePresentationPath::VendorEvaluated &&
		right.path == VRRenderScalePresentationPath::VendorEvaluated &&
		left.compositorCycleToken == a_observation.compositorCycleToken &&
		right.compositorCycleToken == a_observation.compositorCycleToken &&
		left.frame == right.frame &&
		state &&
		(applied.active ||
			(transition.stateFrame != 0 && left.frame > transition.stateFrame)) &&
		HasCompletedVRWorldFrameAfterLatestLoad(state) &&
		state->lastWorldRenderFrame == left.frame &&
		state->lastCompletedWorldRenderFrame == left.frame &&
		left.transitionEpoch == applied.transitionEpoch &&
		right.transitionEpoch == applied.transitionEpoch &&
		left.contractGeneration == applied.contractGeneration &&
		right.contractGeneration == applied.contractGeneration &&
		left.method == applied.method &&
		right.method == applied.method &&
		left.inputWidth == applied.renderEyeWidth &&
		right.inputWidth == applied.renderEyeWidth &&
		left.inputHeight == applied.renderEyeHeight &&
		right.inputHeight == applied.renderEyeHeight &&
		left.expectedInputWidth == applied.renderEyeWidth &&
		right.expectedInputWidth == applied.renderEyeWidth &&
		left.expectedInputHeight == applied.renderEyeHeight &&
		right.expectedInputHeight == applied.renderEyeHeight &&
		left.outputWidth == applied.displayEyeWidth &&
		right.outputWidth == applied.displayEyeWidth &&
		left.outputHeight == applied.displayEyeHeight &&
		right.outputHeight == applied.displayEyeHeight;
	const bool acceptedStereoNativeCycle =
		a_observation.path == VRRenderScalePresentationPath::NativeOriginal &&
		transition.state == VRRenderScaleTransitionState::Stabilizing &&
		applied.valid &&
		!applied.active &&
		applied.transitionEpoch != 0 &&
		transition.targetEpoch == applied.transitionEpoch &&
		(!boot.valid || !boot.active) &&
		left.valid &&
		right.valid &&
		left.path == VRRenderScalePresentationPath::NativeOriginal &&
		right.path == VRRenderScalePresentationPath::NativeOriginal &&
		left.compositorCycleToken == a_observation.compositorCycleToken &&
		right.compositorCycleToken == a_observation.compositorCycleToken &&
		left.frame == right.frame &&
		state &&
		transition.stateFrame != 0 &&
		left.frame > transition.stateFrame &&
		HasCompletedVRWorldFrameAfterLatestLoad(state) &&
		state->lastWorldRenderFrame == left.frame &&
		state->lastCompletedWorldRenderFrame == left.frame &&
		left.transitionEpoch == applied.transitionEpoch &&
		right.transitionEpoch == applied.transitionEpoch &&
		left.contractGeneration == applied.contractGeneration &&
		right.contractGeneration == applied.contractGeneration &&
		left.method == applied.method &&
		right.method == applied.method &&
		applied.renderEyeWidth == applied.displayEyeWidth &&
		applied.renderEyeHeight == applied.displayEyeHeight &&
		left.inputWidth == applied.displayEyeWidth &&
		right.inputWidth == applied.displayEyeWidth &&
		left.inputHeight == applied.displayEyeHeight &&
		right.inputHeight == applied.displayEyeHeight &&
		left.expectedInputWidth == applied.displayEyeWidth &&
		right.expectedInputWidth == applied.displayEyeWidth &&
		left.expectedInputHeight == applied.displayEyeHeight &&
		right.expectedInputHeight == applied.displayEyeHeight &&
		left.outputWidth == applied.displayEyeWidth &&
		right.outputWidth == applied.displayEyeWidth &&
		left.outputHeight == applied.displayEyeHeight &&
		right.outputHeight == applied.displayEyeHeight;
	if (!acceptedStereoVendorCycle &&
		!acceptedStereoNativeCycle) {
		return;
	}
	if (IsSubmitStageDeviceLost() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		HasPendingVRUpscalingTransition() ||
		(IsVendorUpscalingMethod(applied.method) &&
			HasPendingVRVendorRuntimeReset(*this, applied.method))) {
		return;
	}
	const std::shared_lock recreateReadLock(
		Hooks::GetRenderTargetRecreationMutex());
	if (pendingPerfModeRenderTargetRecreate.load(
			std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(
			std::memory_order_acquire)) {
		return;
	}
	if (acceptedStereoVendorCycle) {
		const float2 engineSize{
			static_cast<float>(applied.renderEyeWidth * 2u),
			static_cast<float>(applied.renderEyeHeight)
		};
		const float2 displaySize{
			static_cast<float>(applied.displayEyeWidth * 2u),
			static_cast<float>(applied.displayEyeHeight)
		};
		const bool vendorRuntimeReady =
			applied.active ?
				IsVendorRuntimeReadyForActiveContract(applied.method) :
				CanDispatchExistingVRVendorEvaluation(applied.method);
		if (!vendorRuntimeReady ||
			!AreCommonVendorTexturesReady(applied.method) ||
			!IsVRRenderScalePhysicalTargetProfilePublishableLocked(
				state,
				engineSize,
				displaySize)) {
			return;
		}
	} else {
		const float2 nativeSize{
			static_cast<float>(applied.displayEyeWidth * 2u),
			static_cast<float>(applied.displayEyeHeight)
		};
		if (!IsVRRenderScalePhysicalTargetProfilePublishableLocked(
				state,
				nativeSize,
				nativeSize)) {
			return;
		}
	}

	if (!PublishVRRenderScaleTransitionStable(
			applied.transitionEpoch,
			applied.contractGeneration,
			applied.method,
			a_compositorHoldLockOwned)) {
		return;
	}
	if (acceptedStereoNativeCycle) {
		uint64_t expectedGuardEpoch = applied.transitionEpoch;
		if (vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
				expectedGuardEpoch,
				0,
				std::memory_order_acq_rel,
				std::memory_order_acquire)) {
			ClearVRNativeRestorePresentationWatchdog();
		}
	}
	CompleteVRRenderScaleInfoTransition(
		applied.transitionEpoch,
		acceptedStereoVendorCycle ?
			"accepted stereo submit-stage vendor evaluation" :
			"accepted stereo native presentation",
		acceptedStereoVendorCycle,
		applied.method,
		{ static_cast<float>(applied.displayEyeWidth * 2u),
			static_cast<float>(applied.displayEyeHeight) },
		{ static_cast<float>(applied.renderEyeWidth * 2u),
			static_cast<float>(applied.renderEyeHeight) });
}

Upscaling::VRRenderScaleHotPresentationContract
Upscaling::CaptureVRRenderScaleHotPresentationContractLocked(
	uint64_t a_compositorCycleToken,
	uint32_t a_frame) const
{
	const auto& controller = vrRenderScaleTransitionController;
	VRRenderScaleHotPresentationContract contract{};
	contract.compositorCycleToken = a_compositorCycleToken;
	contract.frame = a_frame;
	contract.revision = controller.revision;
	contract.state = controller.state;
	contract.targetEpoch = controller.targetEpoch;
	contract.stateFrame = controller.stateFrame;
	contract.applied = controller.applied;
	contract.stable = controller.stable;
	contract.presentation = controller.presentation;
	contract.postLoadRecoveryLoadingSerial =
		controller.postLoadRecovery.loadingSerial;
	return contract;
}

Upscaling::VRRenderScaleHotPresentationContract Upscaling::ReadVRRenderScalePresentationContract() const
{
	const std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	return CaptureVRRenderScaleHotPresentationContractLocked(0, 0);
}

Upscaling::VRRenderScaleHotPresentationContract
Upscaling::GetSubmitStageHotPresentationContract(
	uint64_t a_compositorCycleToken,
	uint32_t a_frame)
{
	const bool sameAuthoritativeCycle =
		a_compositorCycleToken != 0 &&
		submitStageHotPresentationContract.compositorCycleToken ==
			a_compositorCycleToken &&
		submitStageHotPresentationContract.frame == a_frame;
	// One cycle keeps one controller publication. Live boot generation checks
	// force a safe presentation fallback if physical ownership changes between eyes.
	if (sameAuthoritativeCycle) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::HotContractReuses);
#endif
		return submitStageHotPresentationContract;
	}

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	submitStageHotPresentationContract =
		CaptureVRRenderScaleHotPresentationContractLocked(
			a_compositorCycleToken,
			a_frame);
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::HotContractPublishes);
#endif
	return submitStageHotPresentationContract;
}
