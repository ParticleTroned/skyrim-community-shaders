#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/DeviceLoss.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoadProbe.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/NeuralRendering/ComputeStateGuard.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Hooks.h"
#include "Menu.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	template <class T, std::size_t N>
	bool ViewsReferenceEitherResourceAndRelease(
		std::array<T*, N>& a_views,
		std::uintptr_t a_firstIdentity,
		std::uintptr_t a_secondIdentity = 0)
	{
		bool referencesResource = false;
		for (auto*& view : a_views) {
			if (!view)
				continue;

			winrt::com_ptr<ID3D11Resource> resource;
			view->GetResource(resource.put());
			const auto identity = GetCOMIdentityAddress(resource.get());
			referencesResource =
				referencesResource ||
				(identity != 0 &&
					(identity == a_firstIdentity ||
						(a_secondIdentity != 0 && identity == a_secondIdentity)));
			view->Release();
			view = nullptr;
		}
		return referencesResource;
	}

	bool HasVRPostLoadCandidateRepairBindingConflict(
		ID3D11DeviceContext* a_context,
		std::uintptr_t a_candidateIdentity,
		std::uintptr_t a_depthIdentity)
	{
		if (!a_context || !a_candidateIdentity || !a_depthIdentity)
			return true;

		const auto shaderStageReadsCandidate = [&](auto&& a_getResources) {
			std::array<
				ID3D11ShaderResourceView*,
				D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT>
				views{};
			a_getResources(views.data());
			return ViewsReferenceEitherResourceAndRelease(
				views,
				a_candidateIdentity);
		};
		constexpr UINT shaderResourceCount =
			D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
		if (shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->VSGetShaderResources(0, shaderResourceCount, a_views);
			}) ||
			shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->HSGetShaderResources(0, shaderResourceCount, a_views);
			}) ||
			shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->DSGetShaderResources(0, shaderResourceCount, a_views);
			}) ||
			shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->GSGetShaderResources(0, shaderResourceCount, a_views);
			}) ||
			shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->PSGetShaderResources(0, shaderResourceCount, a_views);
			}) ||
			shaderStageReadsCandidate([&](ID3D11ShaderResourceView** a_views) {
				a_context->CSGetShaderResources(0, shaderResourceCount, a_views);
			})) {
			return true;
		}

		std::array<
			ID3D11UnorderedAccessView*,
			D3D11_PS_CS_UAV_REGISTER_COUNT>
			computeUAVs{};
		a_context->CSGetUnorderedAccessViews(
			0,
			static_cast<UINT>(computeUAVs.size()),
			computeUAVs.data());
		if (ViewsReferenceEitherResourceAndRelease(
				computeUAVs,
				a_candidateIdentity,
				a_depthIdentity)) {
			return true;
		}

		std::array<
			ID3D11RenderTargetView*,
			D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT>
			renderTargets{};
		ID3D11DepthStencilView* depthStencil = nullptr;
		a_context->OMGetRenderTargets(
			static_cast<UINT>(renderTargets.size()),
			renderTargets.data(),
			&depthStencil);
		const bool renderTargetConflict =
			ViewsReferenceEitherResourceAndRelease(
				renderTargets,
				a_candidateIdentity,
				a_depthIdentity);
		bool depthStencilConflict = false;
		if (depthStencil) {
			winrt::com_ptr<ID3D11Resource> resource;
			depthStencil->GetResource(resource.put());
			const auto identity = GetCOMIdentityAddress(resource.get());
			if (identity == a_candidateIdentity) {
				depthStencilConflict = true;
			} else if (identity == a_depthIdentity) {
				D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
				depthStencil->GetDesc(&desc);
				depthStencilConflict =
					(desc.Flags & D3D11_DSV_READ_ONLY_DEPTH) == 0;
			}
			depthStencil->Release();
		}
		if (renderTargetConflict || depthStencilConflict)
			return true;

		std::array<
			ID3D11UnorderedAccessView*,
			D3D11_PS_CS_UAV_REGISTER_COUNT>
			outputMergerUAVs{};
		a_context->OMGetRenderTargetsAndUnorderedAccessViews(
			0,
			nullptr,
			nullptr,
			0,
			static_cast<UINT>(outputMergerUAVs.size()),
			outputMergerUAVs.data());
		return ViewsReferenceEitherResourceAndRelease(
			outputMergerUAVs,
			a_candidateIdentity,
			a_depthIdentity);
	}
}

VRInSceneOverlaySubmitPolicy::SuppressionReason
Upscaling::GetVRInSceneOverlaySubmitSuppressionReasons() const
{
	using VRInSceneOverlaySubmitPolicy::SuppressionReason;

	if (!globals::game::isVR)
		return SuppressionReason::None;

	SuppressionReason reasons = SuppressionReason::None;

	if (IsVRRenderScaleTransitionSafetyRelevant(*this) && HasPendingVRRenderScaleTransition())
		reasons |= SuppressionReason::RenderScaleTransitionPending;

	if (pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		reasons |= SuppressionReason::RenderTargetRecreatePending;
	}

	const auto requestedMethod = GetConfiguredUpscaleMethodForTransition();
	const auto runtimeMethod = GetRuntimeUpscaleMethod();
	const bool transitionRelevant =
		IsVRRenderScaleTransitionSafetyRelevant(*this, requestedMethod) ||
		IsVRRenderScaleTransitionSafetyRelevant(*this, runtimeMethod);
	if (transitionRelevant) {
		if (postLoadRuntimeResetPending.load(std::memory_order_acquire))
			reasons |= SuppressionReason::RuntimeResetPending;
		if (HasPendingVRVendorRuntimeReset(*this, requestedMethod) ||
			HasPendingVRVendorRuntimeReset(*this, runtimeMethod)) {
			reasons |= SuppressionReason::VendorRuntimeResetPending;
		}
	}

	return reasons;
}

bool Upscaling::ShouldSuppressVRInSceneOverlaySubmit() const
{
	return GetVRInSceneOverlaySubmitSuppressionReasons() !=
	       VRInSceneOverlaySubmitPolicy::SuppressionReason::None;
}

bool Upscaling::IsVRProtectedFullSizeSubmitTexture(const vr::Texture_t* a_texture) const
{
	if (!globals::game::isVR || !a_texture || !a_texture->handle || a_texture->eType != vr::TextureType_DirectX)
		return false;

	return IsVRNativeLayoutSubmitProtectedRenderTargetTexture(static_cast<ID3D11Texture2D*>(a_texture->handle));
}

bool Upscaling::TryRepairVRPostLoadFixedCompositorCandidate(
	ID3D11Texture2D* a_candidateTexture,
	const D3D11_TEXTURE2D_DESC& a_candidateDesc,
	UpscaleMethod a_runtimeMethod,
	uint32_t a_currentFrame,
	uint32_t a_expectedRenderWidth,
	uint32_t a_expectedRenderHeight)
{
	// OpenVR normally submits both eyes serially, but do not let an alternate
	// compositor implementation dispatch two repairs concurrently on D3D11's
	// immediate context while the hold mutex is deliberately released.
	const std::scoped_lock repairLock(vrPostLoadCompositorRepairMutex);

	auto* state = globals::state;
	auto* renderer = globals::game::renderer;
	auto* device = globals::d3d::device;
	auto* context = globals::d3d::context;
	if (!globals::game::isVR ||
		!state ||
		!renderer ||
		!device ||
		!context ||
		context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE ||
		!a_candidateTexture ||
		a_currentFrame == 0 ||
		state->frameCount != a_currentFrame ||
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) ==
			VRPostLoadCompositorHoldState::Idle ||
		IsSubmitStageDeviceLost() ||
		IsOpenCompositeUpscalingBlocked() ||
		IsMainMenuContextActive() ||
		IsLoadingMenuContextActive() ||
		IsNonLoadingVRMenuPresentationContextActive() ||
		state->IsEngineSaveLoadActivityActive() ||
		ShouldDeferVRLoadingPresentationMaskRepair(*this, state) ||
		state->pendingPostLoadRuntimeReset ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		HasPendingVRUpscalingTransition() ||
		HasPendingVRVendorRuntimeReset(*this, a_runtimeMethod) ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this) ||
		IsVRRenderScaleCurrentOrTargetRelevant(*this) ||
		!HasCompletedVRWorldFrameAfterLatestLoad(state) ||
		state->lastWorldRenderFrame != a_currentFrame ||
		state->lastCompletedWorldRenderFrame != a_currentFrame ||
		!IsVendorUpscalingMethod(a_runtimeMethod) ||
		GetConfiguredUpscaleMethodForTransition() != a_runtimeMethod ||
		GetRuntimeUpscaleMethod() != a_runtimeMethod ||
		!IsVRFixedVendorRuntimeStableForPostLoad(*this)) {
		return false;
	}

	const auto& plan = GetRuntimeResolutionPlan();
	if (!IsVRFixedVendorResolutionPlanOwnerExact(plan, a_runtimeMethod) ||
		plan.menuContextActive ||
		plan.knownMenuContextActive ||
		plan.loadingMenuActive ||
		plan.perfModeRestartRequired ||
		!std::isfinite(plan.engineRenderSize.x) ||
		!std::isfinite(plan.engineRenderSize.y) ||
		!std::isfinite(plan.finalOutputSize.x) ||
		!std::isfinite(plan.finalOutputSize.y) ||
		plan.engineRenderSize.x <= 0.0f ||
		plan.engineRenderSize.y <= 0.0f ||
		plan.finalOutputSize.x <= 0.0f ||
		plan.finalOutputSize.y <= 0.0f) {
		return false;
	}

	const uint32_t renderWidth = ClampPositiveDimension(plan.engineRenderSize.x);
	const uint32_t renderHeight = ClampPositiveDimension(plan.engineRenderSize.y);
	const uint32_t displayWidth = ClampPositiveDimension(plan.finalOutputSize.x);
	const uint32_t displayHeight = ClampPositiveDimension(plan.finalOutputSize.y);
	const auto exactDimension = [](float a_actual, uint32_t a_expected) {
		return a_actual == static_cast<float>(a_expected);
	};
	if (!renderWidth ||
		!renderHeight ||
		!displayWidth ||
		!displayHeight ||
		renderWidth != a_expectedRenderWidth ||
		renderHeight != a_expectedRenderHeight ||
		(renderWidth & 1u) != 0 ||
		(displayWidth & 1u) != 0 ||
		!exactDimension(plan.engineRenderSize.x, renderWidth) ||
		!exactDimension(plan.engineRenderSize.y, renderHeight) ||
		!exactDimension(plan.finalOutputSize.x, displayWidth) ||
		!exactDimension(plan.finalOutputSize.y, displayHeight) ||
		displayWidth != ClampPositiveDimension(state->screenSize.x) ||
		displayHeight != ClampPositiveDimension(state->screenSize.y) ||
		a_candidateDesc.Width != displayWidth ||
		a_candidateDesc.Height != displayHeight ||
		a_candidateDesc.ArraySize != 1 ||
		a_candidateDesc.MipLevels != 1 ||
		a_candidateDesc.SampleDesc.Count != 1) {
		return false;
	}

	winrt::com_ptr<ID3D11Device> candidateDevice;
	winrt::com_ptr<ID3D11Device> contextDevice;
	a_candidateTexture->GetDevice(candidateDevice.put());
	context->GetDevice(contextDevice.put());
	const auto deviceIdentity = GetCOMIdentityAddress(device);
	if (!candidateDevice ||
		!contextDevice ||
		!deviceIdentity ||
		GetCOMIdentityAddress(candidateDevice.get()) != deviceIdentity ||
		GetCOMIdentityAddress(contextDevice.get()) != deviceIdentity) {
		return false;
	}

	const auto candidateIdentity = GetCOMIdentityAddress(a_candidateTexture);
	if (!candidateIdentity)
		return false;

	auto& mainTarget =
		renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	auto& vrFramebuffer =
		renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kVR_FRAMEBUFFER];
	ID3D11UnorderedAccessView* registeredUAV = nullptr;
	if (mainTarget.texture &&
		GetCOMIdentityAddress(REX::W32::AsReal(mainTarget.texture)) == candidateIdentity) {
		registeredUAV = REX::W32::AsReal(mainTarget.UAV);
	} else if (
		vrFramebuffer.texture &&
		GetCOMIdentityAddress(REX::W32::AsReal(vrFramebuffer.texture)) == candidateIdentity) {
		registeredUAV = REX::W32::AsReal(vrFramebuffer.UAV);
	} else if (
		sharpenerTexture &&
		sharpenerTexture->resource &&
		GetCOMIdentityAddress(sharpenerTexture->resource.get()) == candidateIdentity) {
		registeredUAV = sharpenerTexture->uav.get();
	} else {
		return false;
	}

	winrt::com_ptr<ID3D11UnorderedAccessView> candidateUAV;
	if (registeredUAV) {
		if (FAILED(registeredUAV->QueryInterface(IID_PPV_ARGS(candidateUAV.put()))) ||
			!candidateUAV) {
			return false;
		}
	} else {
		if ((a_candidateDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) == 0)
			return false;

		const HRESULT createResult =
			candidateDevice->CreateUnorderedAccessView(
				a_candidateTexture,
				nullptr,
				candidateUAV.put());
		if (FAILED(createResult) || !candidateUAV) {
			(void)MarkSubmitStageDeviceLostIfDeviceRemoved(
				"post-load fixed compositor candidate UAV creation");
			return false;
		}
	}

	D3D11_UNORDERED_ACCESS_VIEW_DESC candidateUAVDesc{};
	candidateUAV->GetDesc(&candidateUAVDesc);
	winrt::com_ptr<ID3D11Resource> candidateUAVResource;
	candidateUAV->GetResource(candidateUAVResource.put());
	if (!candidateUAVResource ||
		GetCOMIdentityAddress(candidateUAVResource.get()) != candidateIdentity ||
		candidateUAVDesc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D ||
		candidateUAVDesc.Texture2D.MipSlice != 0) {
		return false;
	}

	auto& mainDepth =
		renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	if (!mainDepth.texture || !mainDepth.depthSRV)
		return false;

	winrt::com_ptr<ID3D11ShaderResourceView> depthSRV;
	if (FAILED(REX::W32::AsReal(mainDepth.depthSRV)->QueryInterface(IID_PPV_ARGS(depthSRV.put()))) ||
		!depthSRV) {
		return false;
	}
	winrt::com_ptr<ID3D11Resource> depthResource;
	depthSRV->GetResource(depthResource.put());
	D3D11_TEXTURE2D_DESC depthDesc{};
	const auto depthIdentity = GetCOMIdentityAddress(depthResource.get());
	if (!depthResource ||
		!depthIdentity ||
		depthIdentity != GetCOMIdentityAddress(REX::W32::AsReal(mainDepth.texture)) ||
		!TryGetTexture2DDesc(depthResource.get(), depthDesc) ||
		depthDesc.ArraySize != 1 ||
		depthDesc.MipLevels != 1 ||
		depthDesc.SampleDesc.Count != 1) {
		return false;
	}
	const bool exactRenderDepth =
		depthDesc.Width == renderWidth &&
		depthDesc.Height == renderHeight;
	const bool exactDisplayDepth =
		depthDesc.Width == displayWidth &&
		depthDesc.Height == displayHeight;
	if (!exactRenderDepth && !exactDisplayDepth)
		return false;

	winrt::com_ptr<ID3D11Device> depthDevice;
	depthResource->GetDevice(depthDevice.put());
	if (!depthDevice ||
		GetCOMIdentityAddress(depthDevice.get()) != deviceIdentity) {
		return false;
	}
	if (HasVRPostLoadCandidateRepairBindingConflict(
			context,
			candidateIdentity,
			depthIdentity)) {
		return false;
	}

	ID3D11ComputeShader* previousCS = nullptr;
	std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES>
		previousClassInstances{};
	UINT previousClassInstanceCount =
		static_cast<UINT>(previousClassInstances.size());
	ID3D11ShaderResourceView* previousSRV = nullptr;
	ID3D11UnorderedAccessView* previousUAV = nullptr;
	ID3D11Buffer* previousCB = nullptr;
	context->CSGetShader(
		&previousCS,
		previousClassInstances.data(),
		&previousClassInstanceCount);
	context->CSGetShaderResources(0, 1, &previousSRV);
	context->CSGetUnorderedAccessViews(0, 1, &previousUAV);
	context->CSGetConstantBuffers(0, 1, &previousCB);
	auto restoreComputeState = ScopeExit([&]() {
		ID3D11ShaderResourceView* nullSRV[1] = { nullptr };
		ID3D11UnorderedAccessView* nullUAV[1] = { nullptr };
		ID3D11Buffer* nullCB[1] = { nullptr };
		context->CSSetShaderResources(0, 1, nullSRV);
		context->CSSetUnorderedAccessViews(0, 1, nullUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, nullCB);
		context->CSSetShader(
			previousCS,
			previousClassInstances.data(),
			previousClassInstanceCount);
		context->CSSetShaderResources(0, 1, &previousSRV);
		context->CSSetUnorderedAccessViews(0, 1, &previousUAV, nullptr);
		context->CSSetConstantBuffers(0, 1, &previousCB);
		if (previousCS)
			previousCS->Release();
		for (UINT index = 0; index < previousClassInstanceCount; ++index) {
			if (previousClassInstances[index])
				previousClassInstances[index]->Release();
		}
		if (previousSRV)
			previousSRV->Release();
		if (previousUAV)
			previousUAV->Release();
		if (previousCB)
			previousCB->Release();
	});

	const uint32_t renderEyeWidth = renderWidth / 2u;
	const uint32_t displayEyeWidth = displayWidth / 2u;
	for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
		if (!DispatchHMDMaskClear(
				candidateUAV.get(),
				depthSRV.get(),
				renderEyeWidth,
				renderHeight,
				displayEyeWidth,
				displayHeight,
				eyeIndex * renderEyeWidth,
				eyeIndex * displayEyeWidth,
				0,
				0,
				true,
				true) ||
			MarkSubmitStageDeviceLostIfDeviceRemoved(
				"post-load fixed compositor candidate mask repair")) {
			return false;
		}
	}

	return true;
}

bool Upscaling::PrepareVRPostLoadCompositorKeepaliveLocked(
	const vr::Texture_t* a_candidateTexture,
	const vr::VRTextureBounds_t* a_candidateBounds,
	uint64_t a_compositorCycleToken,
	VRPostLoadCompositorKeepaliveSubmission& a_submission)
{
	a_submission = {};
	if (static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) ==
		VRPostLoadCompositorHoldState::Idle) {
		return false;
	}

	if (!PrepareVRCompositorKeepaliveSubmissionLocked(
			a_candidateTexture,
			a_candidateBounds,
			a_compositorCycleToken,
			a_submission.texture,
			a_submission.bounds,
			a_submission.lifetime,
			&a_submission.clearedUAV)) {
		return false;
	}

	const uint64_t epoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	if (epoch == 0)
		return false;

	a_submission.token = epoch;
	return a_submission.IsValid();
}

bool Upscaling::PrepareVRCompositorKeepaliveSubmissionLocked(
	const vr::Texture_t* a_candidateTexture,
	const vr::VRTextureBounds_t* a_candidateBounds,
	uint64_t a_compositorCycleToken,
	vr::Texture_t& a_texture,
	vr::VRTextureBounds_t& a_bounds,
	winrt::com_ptr<ID3D11Texture2D>& a_lifetime,
	winrt::com_ptr<ID3D11UnorderedAccessView>* a_clearedUAV)
{
	a_texture = {};
	a_bounds = { 0.0f, 0.0f, 1.0f, 1.0f };
	a_lifetime = nullptr;
	if (a_clearedUAV)
		*a_clearedUAV = nullptr;
	if (!a_candidateTexture ||
		!a_candidateTexture->handle ||
		a_candidateTexture->eType != vr::TextureType_DirectX) {
		vrPostLoadRecoveryLivenessCueActive.store(
			false,
			std::memory_order_release);
		return false;
	}

	a_lifetime.copy_from(
		static_cast<ID3D11Texture2D*>(a_candidateTexture->handle));
	if (!a_lifetime ||
		!ClearVRCompositorCandidateKeepaliveLocked(
			a_lifetime.get(),
			a_candidateTexture->eColorSpace,
			a_compositorCycleToken,
			a_clearedUAV)) {
		vrPostLoadRecoveryLivenessCueActive.store(
			false,
			std::memory_order_release);
		a_lifetime = nullptr;
		return false;
	}

	// Retain the candidate's handle, dimensions, colour space and eye bounds.
	// Clearing hides the scene; the Submit hook can add the post-load status.
	a_texture = *a_candidateTexture;
	a_texture.handle = a_lifetime.get();
	if (a_candidateBounds)
		a_bounds = *a_candidateBounds;
	return a_texture.handle && a_lifetime;
}

bool Upscaling::ClearVRCompositorCandidateKeepaliveLocked(
	ID3D11Texture2D* a_candidateTexture,
	vr::EColorSpace a_colorSpace,
	uint64_t a_compositorCycleToken,
	winrt::com_ptr<ID3D11UnorderedAccessView>* a_clearedUAV)
{
	if (a_clearedUAV)
		*a_clearedUAV = nullptr;
	auto* context = globals::d3d::context;
	if (!a_candidateTexture ||
		!context ||
		context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
		return false;
	}

	const auto candidateIdentity = GetCOMIdentityAddress(a_candidateTexture);
	if (!candidateIdentity)
		return false;

	winrt::com_ptr<ID3D11Device> candidateDevice;
	winrt::com_ptr<ID3D11Device> contextDevice;
	a_candidateTexture->GetDevice(candidateDevice.put());
	context->GetDevice(contextDevice.put());
	if (!candidateDevice ||
		!contextDevice ||
		GetCOMIdentityAddress(candidateDevice.get()) !=
			GetCOMIdentityAddress(contextDevice.get())) {
		return false;
	}
	D3D11_TEXTURE2D_DESC candidateDesc{};
	a_candidateTexture->GetDesc(&candidateDesc);

	winrt::com_ptr<ID3D11UnorderedAccessView> candidateUAV;
	const auto adoptCandidateUAV =
		[&](ID3D11UnorderedAccessView* a_view) {
			if (!a_view)
				return false;
			winrt::com_ptr<ID3D11Resource> viewResource;
			a_view->GetResource(viewResource.put());
			if (!viewResource ||
				GetCOMIdentityAddress(viewResource.get()) != candidateIdentity) {
				return false;
			}
			candidateUAV.copy_from(a_view);
			return true;
		};

	auto* renderer = globals::game::renderer;
	if (renderer) {
		auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		(void)adoptCandidateUAV(
			REX::W32::AsReal(renderTargets[RE::RENDER_TARGETS::kMAIN].UAV));
		if (!candidateUAV) {
			(void)adoptCandidateUAV(
				REX::W32::AsReal(renderTargets[RE::RENDER_TARGETS::kVR_FRAMEBUFFER].UAV));
		}
	}
	const auto adoptTextureUAV = [&](const Texture2D* a_texture) {
		return a_texture &&
		       a_texture->resource &&
		       a_texture->uav &&
		       adoptCandidateUAV(a_texture->uav.get());
	};
	if (!candidateUAV)
		(void)adoptTextureUAV(sharpenerTexture);
	for (uint32_t eyeIndex = 0; eyeIndex < 2 && !candidateUAV; ++eyeIndex) {
		(void)adoptTextureUAV(vrIntermediateColorOut[eyeIndex].get());
		if (!candidateUAV) {
			(void)adoptTextureUAV(
				submitStageDLSSSharpenerTexture[eyeIndex].get());
		}
	}

	bool showLivenessCue = false;
	float livenessCueLinearIntensity = 0.0f;
	const uint64_t holdEpoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	if (a_compositorCycleToken != 0) {
		if (vrPostLoadRecoveryLivenessCueCachedHoldEpoch != holdEpoch ||
			vrPostLoadRecoveryLivenessCueCachedCycleToken !=
				a_compositorCycleToken) {
			const uint64_t currentTickMs = ::GetTickCount64();
			const uint64_t holdStartTickMs =
				vrPostLoadCompositorHoldStartTickMs.load(
					std::memory_order_acquire);
			const bool recoveryOwnerActive =
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_acquire) != 0 ||
				vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
					std::memory_order_acquire) != 0;
			vrPostLoadRecoveryLivenessCueCachedHoldEpoch = holdEpoch;
			vrPostLoadRecoveryLivenessCueCachedCycleToken =
				a_compositorCycleToken;
			vrPostLoadRecoveryLivenessCueCachedActive =
				recoveryOwnerActive &&
				VRVendorRelatchPolicy::ShouldShowExtendedRecoveryLivenessCue({
					.holdEpoch = holdEpoch,
					.holdStartTickMs = holdStartTickMs,
					.currentTickMs = currentTickMs,
					.cueStartDelayMs =
						kVRPostLoadRecoveryLivenessCueDelayMilliseconds,
					.terminalFailureClaimed =
						vrRenderScaleTerminalFailureSignaled.load(
							std::memory_order_acquire),
				});
			vrPostLoadRecoveryLivenessCueCachedLinearIntensity = 0.0f;
			if (vrPostLoadRecoveryLivenessCueCachedActive) {
				const uint64_t pulseElapsedMs =
					currentTickMs - holdStartTickMs -
					kVRPostLoadRecoveryLivenessCueDelayMilliseconds;
				const uint64_t halfPeriodMs =
					kVRPostLoadRecoveryLivenessCuePeriodMilliseconds / 2u;
				const uint64_t pulsePhaseMs =
					pulseElapsedMs %
					kVRPostLoadRecoveryLivenessCuePeriodMilliseconds;
				const float triangle =
					pulsePhaseMs <= halfPeriodMs ?
						static_cast<float>(pulsePhaseMs) /
							static_cast<float>(halfPeriodMs) :
						static_cast<float>(
							kVRPostLoadRecoveryLivenessCuePeriodMilliseconds -
							pulsePhaseMs) /
							static_cast<float>(halfPeriodMs);
				vrPostLoadRecoveryLivenessCueCachedLinearIntensity =
					kVRPostLoadRecoveryLivenessCueMinimum +
					kVRPostLoadRecoveryLivenessCueAmplitude * triangle;
			}
		}
		showLivenessCue = vrPostLoadRecoveryLivenessCueCachedActive;
		livenessCueLinearIntensity =
			vrPostLoadRecoveryLivenessCueCachedLinearIntensity;
	}

	float keepaliveColor[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
	bool cueVisibleForCandidate = false;
	const auto isEightBitPerComponentFormat = [](DXGI_FORMAT a_format) {
		switch (a_format) {
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_R8G8B8A8_UINT:
		case DXGI_FORMAT_R8G8B8A8_SNORM:
		case DXGI_FORMAT_R8G8B8A8_SINT:
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_TYPELESS:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			return true;
		default:
			return false;
		}
	};
	const auto isSrgbViewFormat = [](DXGI_FORMAT a_format) {
		return a_format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
		       a_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
		       a_format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
	};
	const auto linearToSrgb = [](float a_value) {
		const float linear = std::max(a_value, 0.0f);
		return linear <= 0.0031308f ?
		           linear * 12.92f :
		           1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
	};
	const auto srgbToLinear = [](float a_value) {
		const float encoded = std::max(a_value, 0.0f);
		return encoded <= 0.04045f ?
		           encoded / 12.92f :
		           std::pow((encoded + 0.055f) / 1.055f, 2.4f);
	};
	const auto populateKeepaliveColor = [&](DXGI_FORMAT a_viewFormat) {
		keepaliveColor[0] = 0.0f;
		keepaliveColor[1] = 0.0f;
		keepaliveColor[2] = 0.0f;
		keepaliveColor[3] = 1.0f;
		cueVisibleForCandidate = false;
		if (!showLivenessCue)
			return;

		bool sourceIsLinear = false;
		if (a_colorSpace == vr::ColorSpace_Linear) {
			sourceIsLinear = true;
		} else if (a_colorSpace == vr::ColorSpace_Gamma) {
			sourceIsLinear = false;
		} else if (a_colorSpace == vr::ColorSpace_Auto) {
			// Match OpenVR's Auto contract: 8-bit-per-component input is gamma;
			// other formats are linear.
			sourceIsLinear =
				!isEightBitPerComponentFormat(candidateDesc.Format);
		} else {
			return;
		}

		const auto encodeChannel = [&](float a_linearValue) {
			const float sourceValue = sourceIsLinear ?
			                              a_linearValue :
			                              linearToSrgb(a_linearValue);
			// An sRGB RTV encodes its clear input. Invert that conversion so the
			// stored value still matches the OpenVR source color-space contract.
			return isSrgbViewFormat(a_viewFormat) ?
			           srgbToLinear(sourceValue) :
			           sourceValue;
		};
		keepaliveColor[0] = encodeChannel(
			livenessCueLinearIntensity * 0.35f);
		keepaliveColor[1] = encodeChannel(
			livenessCueLinearIntensity * 0.60f);
		keepaliveColor[2] = encodeChannel(livenessCueLinearIntensity);
		cueVisibleForCandidate = true;
	};
	const auto publishSuccessfulClear = [&](bool a_clearSucceeded) {
		if (!a_clearSucceeded)
			return;
		const bool livenessCueWasActive =
			vrPostLoadRecoveryLivenessCueActive.exchange(
				cueVisibleForCandidate,
				std::memory_order_acq_rel);
		if (!cueVisibleForCandidate || livenessCueWasActive)
			return;

		const uint64_t activationTickMs = ::GetTickCount64();
		const uint64_t activationCount =
			vrPostLoadRecoveryLivenessCueActivationCount.fetch_add(
				1,
				std::memory_order_acq_rel) +
			1;
		vrPostLoadRecoveryLivenessCueLastActivationTickMs.store(
			activationTickMs,
			std::memory_order_release);
		vrPostLoadRecoveryLivenessCueLastActivationHoldEpoch.store(
			holdEpoch,
			std::memory_order_release);
		vrPostLoadRecoveryLivenessCueLastActivationCycleToken.store(
			a_compositorCycleToken,
			std::memory_order_release);
		vrPostLoadRecoveryLivenessCueLastActivationColorSpace.store(
			static_cast<uint32_t>(a_colorSpace),
			std::memory_order_release);
		logger::warn(
			"[VRRenderScale][PostLoad] Extended-recovery liveness cue was successfully cleared into a protected compositor candidate. activationCount={} holdEpoch={} compositorCycle={} elapsedMs={} colorSpace={} postMutationEpoch={} preMutationFallbackEpoch={}.",
			activationCount,
			holdEpoch,
			a_compositorCycleToken,
			activationTickMs -
				vrPostLoadCompositorHoldStartTickMs.load(
					std::memory_order_acquire),
			magic_enum::enum_name(a_colorSpace),
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire),
			vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
				std::memory_order_acquire));
	};
	D3D11_UNORDERED_ACCESS_VIEW_DESC candidateUAVDesc{};
	if (candidateUAV) {
		candidateUAV->GetDesc(&candidateUAVDesc);
		if (!SupportsFloatUnorderedAccessClear(candidateUAVDesc.Format))
			candidateUAV = nullptr;
	}
	if (candidateUAV) {
		populateKeepaliveColor(
			candidateUAVDesc.Format);
		context->ClearUnorderedAccessViewFloat(
			candidateUAV.get(),
			keepaliveColor);
		const bool clearSucceeded = !IsD3DDeviceRemovedReason(
			candidateDevice->GetDeviceRemovedReason());
		publishSuccessfulClear(clearSucceeded);
		if (clearSucceeded && a_clearedUAV)
			*a_clearedUAV = std::move(candidateUAV);
		return clearSucceeded;
	}

	const DXGI_FORMAT viewFormat =
		GetRenderTargetViewFormat(candidateDesc.Format);
	if ((candidateDesc.BindFlags & D3D11_BIND_RENDER_TARGET) == 0 ||
		!SupportsRenderTargetView(candidateDevice.get(), viewFormat)) {
		return false;
	}

	D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
	rtvDesc.Format = viewFormat;
	if (candidateDesc.SampleDesc.Count > 1) {
		if (candidateDesc.ArraySize > 1) {
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
			rtvDesc.Texture2DMSArray.FirstArraySlice = 0;
			rtvDesc.Texture2DMSArray.ArraySize = candidateDesc.ArraySize;
		} else {
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
		}
	} else if (candidateDesc.ArraySize > 1) {
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
		rtvDesc.Texture2DArray.MipSlice = 0;
		rtvDesc.Texture2DArray.FirstArraySlice = 0;
		rtvDesc.Texture2DArray.ArraySize = candidateDesc.ArraySize;
	} else {
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		rtvDesc.Texture2D.MipSlice = 0;
	}

	winrt::com_ptr<ID3D11RenderTargetView> candidateRTV;
	if (FAILED(candidateDevice->CreateRenderTargetView(
			a_candidateTexture,
			&rtvDesc,
			candidateRTV.put())) ||
		!candidateRTV) {
		return false;
	}
	Util::SetResourceName(
		candidateRTV.get(),
		"Upscaling::VRCompositorProtectedCandidate RTV");
	populateKeepaliveColor(viewFormat);
	context->ClearRenderTargetView(candidateRTV.get(), keepaliveColor);
	const bool clearSucceeded = !IsD3DDeviceRemovedReason(
		candidateDevice->GetDeviceRemovedReason());
	publishSuccessfulClear(clearSucceeded);
	return clearSucceeded;
}

bool Upscaling::PrepareVRNativeRestoreCompositorKeepalive(
	uint64_t a_expectedGuardEpoch,
	uint64_t a_compositorCycleToken,
	const vr::Texture_t* a_candidateTexture,
	const vr::VRTextureBounds_t* a_candidateBounds,
	VRNativeRestoreCompositorKeepaliveSubmission& a_submission)
{
	a_submission = {};
	if (!globals::game::isVR ||
		a_expectedGuardEpoch == 0 ||
		GetVRNativeRestorePresentationGuardActiveEpoch() !=
			a_expectedGuardEpoch) {
		return false;
	}

	const vr::Texture_t* candidateTexture =
		a_candidateTexture &&
				a_candidateTexture->handle &&
				a_candidateTexture->eType == vr::TextureType_DirectX ?
			a_candidateTexture :
			nullptr;
	vr::Texture_t fallbackTexture{};
	vr::VRTextureBounds_t fallbackBounds{ 0.0f, 0.0f, 0.5f, 1.0f };
	const vr::VRTextureBounds_t* candidateBounds = a_candidateBounds;
	if (!candidateTexture) {
		auto* renderer = globals::game::renderer;
		if (!renderer)
			return false;
		fallbackTexture.handle = renderer->GetRuntimeData().renderTargets
		                             [RE::RENDER_TARGETS::kVR_FRAMEBUFFER]
		                                 .texture;
		fallbackTexture.eType = vr::TextureType_DirectX;
		fallbackTexture.eColorSpace = vr::ColorSpace_Gamma;
		candidateTexture = fallbackTexture.handle ? &fallbackTexture : nullptr;
		candidateBounds = &fallbackBounds;
	}
	if (!candidateTexture)
		return false;

	std::unique_lock lock(vrPostLoadCompositorHoldMutex);
	if (vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire) != a_expectedGuardEpoch) {
		return false;
	}
	if (!PrepareVRCompositorKeepaliveSubmissionLocked(
			candidateTexture,
			candidateBounds,
			a_compositorCycleToken,
			a_submission.texture,
			a_submission.bounds,
			a_submission.lifetime)) {
		lock.unlock();
		(void)MarkSubmitStageDeviceLostIfDeviceRemoved(
			"native restore compositor candidate black clear");
		return false;
	}
	return a_submission.IsValid();
}

void Upscaling::ResetVRPostLoadCompositorHold()
{
	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	ResetVRPostLoadPresentationProtectionLocked();
}

void Upscaling::ResetVRPostLoadPresentationProtectionLocked()
{
	const bool protectedSubmitInFlight =
		vrPostLoadCompositorInFlightSubmitCount != 0;
	if (protectedSubmitInFlight) {
		QuarantineVRPostLoadCompositorCycleLocked(
			vrPostLoadCompositorInFlightCycleToken);
	}
	FinishVRInitialLoadPresentationProtectionLocked(
		protectedSubmitInFlight);
}

void Upscaling::ResetVRPostLoadCompositorHoldLocked(
	VRPostLoadCompositorHoldState a_finalState)
{
	ReleaseVRLoadingFadeInHoldLocked("presentation protection reset");
	uint64_t nextEpoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed) + 1u;
	if (nextEpoch == 0)
		nextEpoch = 1u;
	vrInitialSaveLoadHold = false;
	vrStartupRenderScaleActivationEpoch.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldEpoch.store(nextEpoch, std::memory_order_release);
	vrPostLoadCompositorHoldAwaitingSyncEpoch.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldRoute.store(
		static_cast<uint32_t>(VRPostLoadCompositorHoldRoute::None),
		std::memory_order_release);
	vrPostLoadCompositorHoldLoadingSerial.store(0, std::memory_order_release);
	vrPostLoadCompositorDeadlineFallbackHoldEpoch.store(
		0,
		std::memory_order_release);
	vrPostLoadCompositorDeadlineFallbackLoadingSerial.store(
		0,
		std::memory_order_release);
	vrPostLoadCompositorDeadlineFallbackStartTickMs.store(
		0,
		std::memory_order_release);
	if (!HasLiveVRRenderScaleProviderNeutralRecoveryWorker())
		ClearVRRenderScalePreMutationNativeFallback();
	vrPostLoadCompositorHoldLoadingMenuClosed.store(false, std::memory_order_release);
	vrPostLoadCompositorHoldStartFrame.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldStartTickMs.store(0, std::memory_order_release);
	vrPostLoadRecoveryLivenessCueActive.store(false, std::memory_order_release);
	vrPostLoadRecoveryLivenessCueCachedHoldEpoch = 0;
	vrPostLoadRecoveryLivenessCueCachedCycleToken = 0;
	vrPostLoadRecoveryLivenessCueCachedActive = false;
	vrPostLoadRecoveryLivenessCueCachedLinearIntensity = 0.0f;
	vrPostLoadCompositorHoldReleaseFrame.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldReleaseMethod.store(
		static_cast<uint32_t>(UpscaleMethod::kNONE),
		std::memory_order_release);
	vrPostLoadCompositorHoldReleaseGeneration.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldReleaseSubmitStage.store(false, std::memory_order_release);
	vrPostLoadCompositorHoldReleaseMutationEpoch.store(
		0,
		std::memory_order_release);
	vrPostLoadCompositorHoldCandidateMethod.store(
		static_cast<uint32_t>(UpscaleMethod::kNONE),
		std::memory_order_release);
	vrPostLoadCompositorHoldCandidateGeneration.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldCandidateSubmitStage.store(false, std::memory_order_release);
	for (auto& identity : vrPostLoadCompositorHoldCandidateTextureIdentity)
		identity.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldCandidateTextureFormat.store(
		static_cast<uint32_t>(DXGI_FORMAT_UNKNOWN),
		std::memory_order_release);
	vrPostLoadCompositorHoldCandidateColorSpace.store(
		static_cast<uint32_t>(vr::ColorSpace_Auto),
		std::memory_order_release);
	vrPostLoadCompositorHoldCandidateEyeMaskState.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldCandidateStableFrame.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldCandidateStableFrameCount.store(0, std::memory_order_release);
	const auto clearRepairEvidence = [](VRPostLoadHMDMaskRepairEvidence& a_evidence) {
		a_evidence.eyeMaskState.store(0, std::memory_order_release);
		for (uint32_t eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
			a_evidence.textureIdentity[eyeIndex].store(0, std::memory_order_release);
			a_evidence.method[eyeIndex].store(
				static_cast<uint32_t>(UpscaleMethod::kNONE),
				std::memory_order_release);
			a_evidence.generation[eyeIndex].store(0, std::memory_order_release);
		}
	};
	clearRepairEvidence(vrPostLoadCompositorHoldFixedRepair);
	clearRepairEvidence(vrPostLoadCompositorHoldSubmitRepair);
	vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldReleasedEyeMaskState.store(0, std::memory_order_release);
	vrPostLoadCompositorHoldState.store(
		static_cast<uint32_t>(a_finalState),
		std::memory_order_release);
}

void Upscaling::FinishVRInitialLoadPresentationProtectionLocked(
	bool a_preservePublishedQuarantine)
{
	// Callers already own the compositor-hold mutex. Serialize every generic
	// retirement as hold -> physical so a creator cannot publish a new mutation
	// between the marker check and resetting the hold/fade.
	const std::scoped_lock mutationLock(
		vrRenderScalePhysicalMutationMutex);
	FinishVRInitialLoadPresentationProtectionPhysicalLocked(
		a_preservePublishedQuarantine);
}

void Upscaling::FinishVRInitialLoadPresentationProtectionPhysicalLocked(
	bool a_preservePublishedQuarantine)
{
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0) {
		// A timeout, failed keepalive, or unrelated reset must not expose a target
		// generation whose native creator has run but whose coherent stereo result
		// has not yet been accepted. The exact stereo release clears this boundary
		// before entering here.
		return;
	}
	if (vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire)) {
		// Terminal ownership freezes both serialized recovery and its compositor
		// cover. SignalVRRenderScaleTerminalFailure holds the physical mutex while
		// publishing this flag, so cleanup cannot expose presentation during the
		// fatal log/exception window after a physical marker has already cleared.
		return;
	}
	const uint32_t exactCycleOccupiedEyeMask =
		vrPostLoadCompositorKeepaliveOccupiedEyeMask |
		vrPostLoadCompositorReleaseOccupiedEyeMask |
		vrPostLoadCompositorUnknownOccupiedEyeMask;
	const uint32_t prePoseOccupiedEyeMask =
		vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask |
		vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask;
	if (!a_preservePublishedQuarantine) {
		if (vrPostLoadCompositorKeepaliveOccupiedCycleToken != 0 &&
			exactCycleOccupiedEyeMask != 0) {
			QuarantineVRPostLoadCompositorCycleLocked(
				vrPostLoadCompositorKeepaliveOccupiedCycleToken);
		} else if (prePoseOccupiedEyeMask != 0) {
			QuarantineVRPostLoadCompositorCycleLocked(0);
		}
	}
	vrPostLoadCompositorCycleDrainPending.store(true, std::memory_order_release);
	vrInitialLoadPresentationProtectionActive.store(false, std::memory_order_release);
	ResetVRPostLoadCompositorHoldLocked();
	(void)TryRetireVRRenderScalePostMutationSerializationLocked();
}

void Upscaling::QuarantineVRPostLoadCompositorCycleLocked(
	uint64_t a_compositorCycleToken)
{
	if (a_compositorCycleToken == 0) {
		vrPostLoadCompositorQuarantinedCycleToken.store(
			0,
			std::memory_order_release);
		vrPostLoadCompositorPrePoseCycleQuarantined.store(
			true,
			std::memory_order_release);
	} else {
		vrPostLoadCompositorPrePoseCycleQuarantined.store(
			false,
			std::memory_order_release);
		vrPostLoadCompositorQuarantinedCycleToken.store(
			a_compositorCycleToken,
			std::memory_order_release);
	}
	vrPostLoadCompositorQuarantineDeadlineTickMs.store(
		::GetTickCount64() + kVRPostLoadCompositorQuarantineMaxMilliseconds,
		std::memory_order_release);
}

void Upscaling::NotifyVRPostLoadCompositorCycleStarted(
	uint64_t a_compositorCycleToken,
	bool a_poseBoundaryAccepted)
{
	if (a_compositorCycleToken == 0)
		return;
	submitSource.BeginCycle(a_compositorCycleToken);
	InvalidateVRRenderScaleStereoPresentationPacket();
	if (a_poseBoundaryAccepted) {
		ServiceSubmitStageVendorResumePromotion(a_compositorCycleToken);
		ServiceVRNativeRestorePresentationRecovery(
			a_compositorCycleToken);
	}
	if (!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive() &&
		!vrPostLoadCompositorCycleDrainPending.load(std::memory_order_acquire) &&
		vrPostLoadCompositorQuarantineDeadlineTickMs.load(std::memory_order_acquire) == 0) {
		return;
	}

	std::unique_lock holdLock(vrPostLoadCompositorHoldMutex);
	if (vrPostLoadCompositorKeepaliveOccupiedCycleToken !=
		a_compositorCycleToken) {
		vrPostLoadCompositorKeepaliveOccupiedCycleToken = 0;
		vrPostLoadCompositorKeepaliveOccupiedEyeMask = 0;
		vrPostLoadCompositorReleaseOccupiedEyeMask = 0;
		vrPostLoadCompositorUnknownOccupiedEyeMask = 0;
		vrPostLoadCompositorReleaseOccupiedEpoch.fill(0);
	}
	vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask = 0;
	vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask = 0;

	if (vrPostLoadCompositorQuarantinedCycleToken.load(
			std::memory_order_acquire) != a_compositorCycleToken) {
		vrPostLoadCompositorQuarantinedCycleToken.store(
			0,
			std::memory_order_release);
		vrPostLoadCompositorPrePoseCycleQuarantined.store(
			false,
			std::memory_order_release);
		vrPostLoadCompositorQuarantineDeadlineTickMs.store(
			0,
			std::memory_order_release);
	}

	if (vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire) &&
		vrPostLoadCompositorHoldLoadingMenuClosed.load(std::memory_order_acquire)) {
		uint64_t holdStartTickMs =
			vrPostLoadCompositorHoldStartTickMs.load(std::memory_order_acquire);
		if (holdStartTickMs == 0 &&
			!IsMainMenuContextActive() &&
			!IsLoadingMenuContextActive()) {
			holdStartTickMs = ::GetTickCount64();
			vrPostLoadCompositorHoldStartTickMs.store(
				holdStartTickMs,
				std::memory_order_release);
		}

		const auto holdRoute = static_cast<VRPostLoadCompositorHoldRoute>(
			vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire));
		const uint64_t softDeadlineMs =
			GetVRPostLoadCompositorHoldSoftDeadlineMilliseconds(holdRoute);
		const uint64_t hardDeadlineMs =
			GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(holdRoute);
		const uint64_t currentTickMs = ::GetTickCount64();
		if (holdStartTickMs != 0 &&
			hardDeadlineMs != 0 &&
			currentTickMs - holdStartTickMs >= hardDeadlineMs) {
			const bool physicalRecoveryOwned =
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire) != 0;
			const bool transitionPendingOrApplying =
				pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire) ||
				perfModeRenderTargetRecreateInProgress.load(
					std::memory_order_acquire);
			const auto deadlineAction =
				VRVendorRelatchPolicy::SelectPresentationDeadlineAction(
					transitionPendingOrApplying,
					physicalRecoveryOwned);
			if (deadlineAction ==
				VRVendorRelatchPolicy::PresentationDeadlineAction::ContinueCoveredRecovery) {
				// The native creator has crossed the irreversible boundary. A bounded
				// visible timeout is unsafe here: keep the black compositor contract
				// while serialized recovery converges on a coherent stereo generation.
				if (vrPostLoadCompositorInFlightSubmitCount == 0) {
					(void)vrPostLoadCompositorCycleDrainPending.exchange(
						false,
						std::memory_order_acq_rel);
				}
				holdLock.unlock();
				ServiceVRRenderScalePostMutationWatchdog(
					"post-load compositor hard deadline");
				return;
			}
			if (deadlineAction ==
				VRVendorRelatchPolicy::PresentationDeadlineAction::RequestPreMutationFallback) {
				const uint64_t loadingSerial =
					vrPostLoadCompositorHoldLoadingSerial.load(
						std::memory_order_acquire);
				const uint64_t holdEpoch =
					vrPostLoadCompositorHoldEpoch.load(
						std::memory_order_acquire);
				uint64_t expectedEpoch = 0;
				if (holdEpoch != 0 &&
					vrPostLoadCompositorDeadlineFallbackHoldEpoch.load(
						std::memory_order_relaxed) == 0) {
					// The hold mutex provides a single publisher. Store the immutable
					// recovery tuple before publishing its nonzero epoch; repeated hard-
					// deadline observations must not renew the clock.
					vrPostLoadCompositorDeadlineFallbackLoadingSerial.store(
						loadingSerial,
						std::memory_order_relaxed);
					vrPostLoadCompositorDeadlineFallbackStartTickMs.store(
						std::max<uint64_t>(currentTickMs, 1u),
						std::memory_order_relaxed);
				}
				if (holdEpoch != 0 &&
					vrPostLoadCompositorDeadlineFallbackHoldEpoch.compare_exchange_strong(
						expectedEpoch,
						holdEpoch,
						std::memory_order_acq_rel,
						std::memory_order_acquire)) {
					logger::warn(
						"[VRRenderScale][PostLoad] Presentation hard deadline requested pre-mutation stable fallback holdEpoch={} loadingSerial={} elapsedMs={} hardDeadlineMs={}.",
						holdEpoch,
						loadingSerial,
						currentTickMs - holdStartTickMs,
						hardDeadlineMs);
				}
				if (vrPostLoadCompositorInFlightSubmitCount == 0) {
					(void)vrPostLoadCompositorCycleDrainPending.exchange(
						false,
						std::memory_order_acq_rel);
				}
				return;
			}
			if (ShouldEmitUpscalingDiagLogs()) {
				logger::debug(
					"[Upscaling][Diag] Released proven-idle post-load compositor hold at stereo-cycle boundary after hard deadline elapsedMs={} softDeadlineMs={} graceMs={} hardDeadlineMs={}.",
					currentTickMs - holdStartTickMs,
					softDeadlineMs,
					kVRPostLoadCompositorHoldHardDeadlineGraceMilliseconds,
					hardDeadlineMs);
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			const auto probeRoute =
				holdRoute == VRPostLoadCompositorHoldRoute::MainMenuLoad ?
					VRLoadPresentationHAMProbeHandoffRoute::MainMenuLoad :
				holdRoute == VRPostLoadCompositorHoldRoute::InGameLoad ?
					VRLoadPresentationHAMProbeHandoffRoute::InGameLoad :
					VRLoadPresentationHAMProbeHandoffRoute::Unknown;
			const VRLoadPresentationHAMProbeHandoff timeoutHandoff{
				.source = VRLoadPresentationHAMProbeHandoffSource::TimeoutRelease,
				.route = probeRoute,
				.protectionEpoch = vrPostLoadCompositorHoldEpoch.load(
					std::memory_order_acquire),
				.loadingSerial = vrPostLoadCompositorHoldLoadingSerial.load(
					std::memory_order_acquire),
				.compositorCycleToken = a_compositorCycleToken,
				.holdElapsedMs = currentTickMs - holdStartTickMs,
				.softDeadlineMs = softDeadlineMs,
				.hardDeadlineMs = hardDeadlineMs,
				.timeoutElapsedMs = currentTickMs - holdStartTickMs,
				.timeoutBudgetMs = hardDeadlineMs,
			};
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
			// WaitGetPoses publishes this fresh cycle token only after Notify
			// returns, so no Submit can claim the marker before the production
			// timeout reset below. Publishing first also leaves no reset-to-marker
			// observation gap for the first real submit.
			ArmVRLoadPresentationHAMProbeTimeoutHandoff(timeoutHandoff);
#endif
			FinishVRInitialLoadPresentationProtectionLocked();
		}
	}

	if (vrPostLoadCompositorInFlightSubmitCount == 0)
		(void)vrPostLoadCompositorCycleDrainPending.exchange(
			false,
			std::memory_order_acq_rel);
}

bool Upscaling::ArmVRPostLoadCompositorHold(
	bool a_awaitingStabilizerSync,
	bool a_beginLoadProtection,
	VRPostLoadCompositorHoldRoute a_route,
	uint64_t a_loadingSerial,
	uint64_t a_expectedIdleEpoch)
{
	const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
	if (a_expectedIdleEpoch != 0 &&
		(a_expectedIdleEpoch != vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed) ||
			a_loadingSerial != vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed) ||
			IsVRPostLoadCompositorHoldActive())) {
		return false;
	}
	if (a_route == VRPostLoadCompositorHoldRoute::RenderTransition &&
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) !=
			VRPostLoadCompositorHoldState::Idle) {
		// Save-load or an earlier render change already owns the fade. Preserve
		// its original close-owned deadline instead of renewing black.
		return false;
	}
	if ((!a_beginLoadProtection &&
			!vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire)) ||
		!globals::game::isVR ||
		IsOpenCompositeUpscalingBlocked() ||
		IsRenderDocUpscalingBlocked()) {
		FinishVRInitialLoadPresentationProtectionLocked();
		return false;
	}

	if (a_route == VRPostLoadCompositorHoldRoute::None) {
		a_route = static_cast<VRPostLoadCompositorHoldRoute>(
			vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire));
	}
	if (a_loadingSerial == 0) {
		a_loadingSerial =
			vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire);
	}
	if (a_route == VRPostLoadCompositorHoldRoute::None) {
		FinishVRInitialLoadPresentationProtectionLocked();
		return false;
	}

	std::unique_lock serialLock(
		g_vrLoadingTransitionSerialMutex,
		std::defer_lock);
	bool loadingSerialOpen = false;
	if (a_loadingSerial != 0) {
		serialLock.lock();
		if (g_vrLoadingTransitionSerial.load(std::memory_order_relaxed) !=
			a_loadingSerial) {
			return false;
		}
		loadingSerialOpen =
			g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
		if (a_route == VRPostLoadCompositorHoldRoute::RenderTransition &&
			!loadingSerialOpen &&
			!IsLoadingTransitionTailActive(globals::state)) {
			return false;
		}
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_beginLoadProtection)
		ResetVRLoadPresentationHAMProbeTimeoutHandoff();
#endif

	const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
	const bool renderTransitionCover =
		a_route == VRPostLoadCompositorHoldRoute::RenderTransition;
	if (!IsVendorUpscalingMethod(configuredMethod) &&
		!a_awaitingStabilizerSync &&
		!renderTransitionCover) {
		FinishVRInitialLoadPresentationProtectionLocked();
		return false;
	}
	// Keep the lock-free Submit-hook gate observably active throughout the
	// reset/arm transaction. A hook call that sees Armed blocks on this mutex
	// until the new epoch and all of its fields are coherent.
	vrPostLoadCompositorHoldState.store(
		static_cast<uint32_t>(VRPostLoadCompositorHoldState::Armed),
		std::memory_order_release);
	ResetVRPostLoadCompositorHoldLocked(
		VRPostLoadCompositorHoldState::Armed);
	vrReleasedStartupMask = {};
	vrPostLoadCompositorHoldRoute.store(
		static_cast<uint32_t>(a_route),
		std::memory_order_release);
	vrPostLoadCompositorHoldLoadingSerial.store(
		a_loadingSerial,
		std::memory_order_release);
	const uint64_t epoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	if (a_awaitingStabilizerSync)
		vrPostLoadCompositorHoldAwaitingSyncEpoch.store(epoch, std::memory_order_release);
	if (!globals::features::vr.InstallSubmitHook()) {
		FinishVRInitialLoadPresentationProtectionLocked();
		return false;
	}
	if (renderTransitionCover && !loadingSerialOpen) {
		vrPostLoadCompositorHoldLoadingMenuClosed.store(
			true,
			std::memory_order_release);
		uint64_t startTickMs =
			g_vrLoadingTransitionCloseTickMs.load(std::memory_order_acquire);
		if (startTickMs == 0)
			startTickMs = ::GetTickCount64();
		vrPostLoadCompositorHoldStartTickMs.store(
			startTickMs,
			std::memory_order_release);
	}
	// Publish the per-load lifecycle only after the epoch, hold state, and hook
	// are coherent. Submit can then observe either the old inactive state or the
	// complete new transaction, never an active flag paired with an old epoch.
	vrInitialLoadPresentationProtectionActive.store(true, std::memory_order_release);
	return true;
}

void Upscaling::ArmVRRenderTransitionCompositorCover(
	uint64_t a_loadingSerial,
	const char* a_reason)
{
	if (!globals::game::isVR ||
		a_loadingSerial == 0 ||
		IsOpenCompositeUpscalingBlocked()) {
		return;
	}

	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	const bool serialOpen =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire);
	const bool transitionTailActive =
		IsLoadingTransitionTailActive(globals::state);
	const bool presentationCoverActive = IsVRPostLoadCompositorHoldActive();
	if (!VRVendorRelatchPolicy::ShouldArmRenderTransitionCover({
			.isVR = true,
			.renderChangePublished = true,
			.loadingSerialMatches = a_loadingSerial == currentLoadingSerial,
			.loadingTransitionOpenOrTail = serialOpen || transitionTailActive,
			.presentationCoverActive = presentationCoverActive,
		})) {
		return;
	}

	// A save-load cover is stronger and already owns the same transition. The
	// admission policy above preserves its longer route and stereo evidence.

	if (!ArmVRPostLoadCompositorHold(
			false,
			true,
			VRPostLoadCompositorHoldRoute::RenderTransition,
			a_loadingSerial)) {
		return;
	}

	logger::debug(
		"[Upscaling] Armed bounded render-transition compositor cover serial={} reason={}.",
		a_loadingSerial,
		a_reason && *a_reason ? a_reason : "render contract changed");
}

bool Upscaling::IsVRPostLoadCompositorHoldOwnedByLoadingSerial(
	uint64_t a_loadingSerial) const noexcept
{
	return a_loadingSerial != 0 &&
	       static_cast<VRPostLoadCompositorHoldRoute>(
			   vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire)) !=
	           VRPostLoadCompositorHoldRoute::None &&
	       vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire) ==
	           a_loadingSerial;
}

void Upscaling::NotifyVRPostLoadCompositorLoadingMenuOpened(
	uint64_t a_loadingSerial)
{
	if (a_loadingSerial == 0)
		return;

	const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
	const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
	if (g_vrLoadingTransitionSerial.load(std::memory_order_relaxed) !=
			a_loadingSerial ||
		!g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed)) {
		return;
	}
	if (!vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire) ||
		static_cast<VRPostLoadCompositorHoldRoute>(
			vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire)) ==
			VRPostLoadCompositorHoldRoute::None) {
		return;
	}

	uint64_t expectedSerial = 0;
	(void)vrPostLoadCompositorHoldLoadingSerial.compare_exchange_strong(
		expectedSerial,
		a_loadingSerial,
		std::memory_order_acq_rel,
		std::memory_order_acquire);
}

void Upscaling::NotifyVRPostLoadCompositorLoadingMenuClosed(
	uint64_t a_loadingSerial, std::optional<uint32_t> a_closeFrame)
{
	const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
	const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
	if (g_vrLoadingTransitionSerial.load(std::memory_order_relaxed) !=
			a_loadingSerial ||
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
		(a_closeFrame && *a_closeFrame != g_vrLoadingTransitionCloseFrame.load(std::memory_order_relaxed))) {
		return;
	}
	const uint64_t ownedLoadingSerial =
		vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire);
	if (!vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire) ||
		static_cast<VRPostLoadCompositorHoldRoute>(
			vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire)) ==
			VRPostLoadCompositorHoldRoute::None ||
		ownedLoadingSerial != a_loadingSerial) {
		return;
	}

	vrPostLoadCompositorHoldLoadingMenuClosed.store(true, std::memory_order_release);
	uint64_t expectedStartTick = 0;
	(void)vrPostLoadCompositorHoldStartTickMs.compare_exchange_strong(
		expectedStartTick,
		::GetTickCount64(),
		std::memory_order_acq_rel,
		std::memory_order_acquire);
}

void Upscaling::ObserveVRFaderMessage(const RE::UIMessage& a_message)
{
	if (!globals::game::isVR || !a_message.data)
		return;

	auto* faderData = skyrim_cast<RE::FaderData*>(a_message.data);
	if (!faderData)
		return;

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	if (faderData->isFadingOut) {
		// Never let an older transition's fade-in hold freeze a newer fade-out.
		ReleaseVRLoadingFadeInHoldLocked("new fade-out");
		ResetVRLoadingFadeClockLocked();
		return;
	}

	const auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	const bool presentationCoverActive =
		vrInitialLoadPresentationProtectionActive.load(
			std::memory_order_acquire) &&
		holdState != VRPostLoadCompositorHoldState::Idle &&
		holdState != VRPostLoadCompositorHoldState::Completed;
	const bool releaseAlreadyScheduled =
		holdState == VRPostLoadCompositorHoldState::ReleaseScheduled;
	if (!VRVendorRelatchPolicy::ShouldHoldLoadingFadeIn({
			.isVR = true,
			.blackFade = faderData->isBlack,
			.fadingIn = true,
			.presentationCoverActive = presentationCoverActive,
			.loadingMenuClosed =
				vrPostLoadCompositorHoldLoadingMenuClosed.load(
					std::memory_order_acquire),
			.releaseAlreadyScheduled = releaseAlreadyScheduled,
		})) {
		if (vrPostLoadFaderHoldEpoch.load(std::memory_order_acquire) == 0)
			ResetVRLoadingFadeClockLocked();
		return;
	}

	const uint64_t epoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	if (epoch == 0)
		return;
	const uint64_t loadingSerial =
		vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire);

	const uint64_t previousEpoch =
		vrPostLoadFaderHoldEpoch.load(std::memory_order_acquire);
	const uint64_t previousLoadingSerial =
		vrPostLoadFaderHoldLoadingSerial.load(std::memory_order_acquire);
	if (previousEpoch != epoch || previousLoadingSerial != loadingSerial) {
		ResetVRLoadingFadeClockLocked();
		// Publish the owner payload before the epoch. ShouldFreeze... acquires the
		// epoch first and can therefore never pair a new epoch with stale serial.
		vrPostLoadFaderHoldLoadingSerial.store(
			loadingSerial,
			std::memory_order_relaxed);
		vrPostLoadFaderHoldEpoch.store(epoch, std::memory_order_release);
		logger::debug(
			"[Upscaling] Held Skyrim's black loading fade-in at its first frame for compositor epoch {} loadingSerial={}.",
			epoch,
			loadingSerial);
	}
}

bool Upscaling::ShouldFreezeVRLoadingFadeInLocked()
{
	const uint64_t heldEpoch =
		vrPostLoadFaderHoldEpoch.load(std::memory_order_acquire);
	if (heldEpoch == 0)
		return false;
	const uint64_t heldLoadingSerial =
		vrPostLoadFaderHoldLoadingSerial.load(std::memory_order_acquire);

	const uint64_t currentEpoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	const uint64_t currentHoldLoadingSerial =
		vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire);
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	const auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	const bool keepFrozen =
		vrInitialLoadPresentationProtectionActive.load(
			std::memory_order_acquire) &&
		heldEpoch == currentEpoch &&
		heldLoadingSerial == currentHoldLoadingSerial &&
		(heldLoadingSerial == 0 || heldLoadingSerial == currentLoadingSerial) &&
		vrPostLoadCompositorHoldLoadingMenuClosed.load(
			std::memory_order_acquire) &&
		holdState != VRPostLoadCompositorHoldState::Idle &&
		holdState != VRPostLoadCompositorHoldState::Completed;
	if (keepFrozen)
		return true;

	uint64_t expectedEpoch = heldEpoch;
	(void)vrPostLoadFaderHoldEpoch.compare_exchange_strong(
		expectedEpoch,
		0,
		std::memory_order_acq_rel,
		std::memory_order_acquire);
	if (expectedEpoch == heldEpoch) {
		vrPostLoadFaderHoldLoadingSerial.store(0, std::memory_order_release);
	}
	return false;
}

uint32_t Upscaling::ResolveVRLoadingFadeCurrentTime(
	uint32_t a_currentTime,
	bool& a_freezeAdvance)
{
	// The owner decision, frozen timestamp, and resume offset are one UI-clock
	// transaction. A compositor release/new fade message uses the same mutex and
	// therefore cannot land between the decision and its clock update.
	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	constexpr uint32_t kNoFrozenCurrentTime =
		std::numeric_limits<uint32_t>::max();
	a_freezeAdvance = false;
	if (ShouldFreezeVRLoadingFadeInLocked()) {
		uint32_t frozenCurrentTime =
			vrPostLoadFaderFrozenCurrentTime.load(std::memory_order_acquire);
		if (frozenCurrentTime == kNoFrozenCurrentTime) {
			uint32_t expected = kNoFrozenCurrentTime;
			(void)vrPostLoadFaderFrozenCurrentTime.compare_exchange_strong(
				expected,
				a_currentTime,
				std::memory_order_acq_rel,
				std::memory_order_acquire);
			frozenCurrentTime =
				vrPostLoadFaderFrozenCurrentTime.load(
					std::memory_order_acquire);
		}

		a_freezeAdvance = true;
		return frozenCurrentTime;
	}

	const uint32_t frozenCurrentTime =
		vrPostLoadFaderFrozenCurrentTime.exchange(
			kNoFrozenCurrentTime,
			std::memory_order_acq_rel);
	if (frozenCurrentTime != kNoFrozenCurrentTime) {
		// Unsigned subtraction deliberately preserves the correct duration if the
		// 32-bit UI clock wraps while a transition is held.
		vrPostLoadFaderCurrentTimeOffset.store(
			a_currentTime - frozenCurrentTime,
			std::memory_order_release);
		// The first released movie update is t=0. Normal advancement begins on
		// the following frame, matching Skyrim's unmodified fade-in sequence.
		a_freezeAdvance = true;
	}

	return a_currentTime -
	       vrPostLoadFaderCurrentTimeOffset.load(std::memory_order_acquire);
}

void Upscaling::ResetVRLoadingFadeClockLocked()
{
	vrPostLoadFaderFrozenCurrentTime.store(
		std::numeric_limits<uint32_t>::max(),
		std::memory_order_release);
	vrPostLoadFaderCurrentTimeOffset.store(0, std::memory_order_release);
}

void Upscaling::ReleaseVRLoadingFadeInHoldLocked(const char* a_reason)
{
	const uint64_t heldEpoch =
		vrPostLoadFaderHoldEpoch.exchange(0, std::memory_order_acq_rel);
	const uint64_t heldLoadingSerial =
		vrPostLoadFaderHoldLoadingSerial.exchange(0, std::memory_order_acq_rel);
	if (heldEpoch == 0)
		return;

	logger::debug(
		"[Upscaling] Released Skyrim's held loading fade-in at compositor epoch {} loadingSerial={} reason={}.",
		heldEpoch,
		heldLoadingSerial,
		a_reason && *a_reason ? a_reason : "unspecified");
}

uint64_t Upscaling::GetVRPostLoadCompositorHoldSoftDeadlineMilliseconds(
	VRPostLoadCompositorHoldRoute a_route) noexcept
{
	switch (a_route) {
	case VRPostLoadCompositorHoldRoute::MainMenuLoad:
		return kVRPostLoadCompositorMainMenuHoldSoftDeadlineMilliseconds;
	case VRPostLoadCompositorHoldRoute::InGameLoad:
		return kVRPostLoadCompositorInGameHoldSoftDeadlineMilliseconds;
	case VRPostLoadCompositorHoldRoute::RenderTransition:
		return kVRRenderTransitionCompositorHoldSoftDeadlineMilliseconds;
	default:
		return 0;
	}
}

uint64_t Upscaling::GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(
	VRPostLoadCompositorHoldRoute a_route) noexcept
{
	const uint64_t softDeadlineMs =
		GetVRPostLoadCompositorHoldSoftDeadlineMilliseconds(a_route);
	return softDeadlineMs != 0 ?
	           softDeadlineMs + kVRPostLoadCompositorHoldHardDeadlineGraceMilliseconds :
	           0;
}

bool Upscaling::IsVRInitialLoadPresentationProtectionActive() const noexcept
{
	return vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire);
}

VRLoadingStatusPolicy::Snapshot Upscaling::GetVRLoadingStatus() const
{
	if (!globals::game::isVR || !IsVRInitialLoadPresentationProtectionActive())
		return {};

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	const auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	if (!IsVRInitialLoadPresentationProtectionActive() ||
		holdState == VRPostLoadCompositorHoldState::Idle ||
		holdState == VRPostLoadCompositorHoldState::Completed ||
		!vrPostLoadCompositorHoldLoadingMenuClosed.load(std::memory_order_acquire))
		return {};

	auto status = VRLoadingStatusPolicy::Select(
		true, true, false,
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire),
		vrPostLoadCompositorHoldStartTickMs.load(std::memory_order_acquire),
		::GetTickCount64());
	if (!status.IsVisible())
		return status;
	if (IsLoadingMenuContextActive() || IsNonLoadingVRMenuPresentationContextActive())
		return {};
	status.coverEpoch = vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	return status;
}

uint64_t Upscaling::BeginVRPostLoadCompositorSubmitScope(
	uint64_t a_compositorCycleToken)
{
	if (!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive()) {
		return 0;
	}

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	if (!vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire) &&
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) ==
			VRPostLoadCompositorHoldState::Idle) {
		return 0;
	}

	const uint64_t epoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	if (epoch == 0)
		return 0;
	if (vrPostLoadCompositorInFlightSubmitCount == 0) {
		vrPostLoadCompositorInFlightCycleToken = a_compositorCycleToken;
	} else if (
		vrPostLoadCompositorInFlightCycleToken != a_compositorCycleToken) {
		// Protected scene submits are serialized by the OpenVR hook. If an
		// unexpected overlap crosses WaitGetPoses, protect the newest boundary;
		// the older compositor cycle is already closed.
		vrPostLoadCompositorInFlightCycleToken = a_compositorCycleToken;
	}
	++vrPostLoadCompositorInFlightSubmitCount;
	return epoch;
}

void Upscaling::EndVRPostLoadCompositorSubmitScope(uint64_t a_scopeEpoch)
{
	if (a_scopeEpoch == 0)
		return;

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	if (vrPostLoadCompositorInFlightSubmitCount == 0)
		return;
	--vrPostLoadCompositorInFlightSubmitCount;
	if (vrPostLoadCompositorInFlightSubmitCount == 0)
		vrPostLoadCompositorInFlightCycleToken = 0;
}

bool Upscaling::IsVRPostLoadCompositorHoldActive() const noexcept
{
	return static_cast<VRPostLoadCompositorHoldState>(
			   vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) !=
	       VRPostLoadCompositorHoldState::Idle;
}

bool Upscaling::ShouldQuarantineVRPostLoadCompositorCycle(
	uint64_t a_compositorCycleToken) const noexcept
{
	const uint64_t quarantineDeadline =
		vrPostLoadCompositorQuarantineDeadlineTickMs.load(std::memory_order_acquire);
	const bool quarantineLive =
		quarantineDeadline != 0 &&
		::GetTickCount64() <= quarantineDeadline;
	if (quarantineLive) {
		if (a_compositorCycleToken == 0) {
			return vrPostLoadCompositorPrePoseCycleQuarantined.load(
				std::memory_order_acquire);
		}
		if (vrPostLoadCompositorQuarantinedCycleToken.load(
				std::memory_order_acquire) == a_compositorCycleToken) {
			return true;
		}
	}
	return false;
}

bool Upscaling::ShouldSuppressVRPostLoadCompositorSubmit(
	vr::EVREye a_eye,
	const vr::Texture_t* a_texture,
	const vr::VRTextureBounds_t* a_bounds,
	const VRRenderScalePresentationObservation* a_presentationObservation,
	uint64_t a_compositorCycleToken,
	uint64_t& a_releaseToken,
	VRPostLoadCompositorKeepaliveSubmission& a_keepaliveSubmission)
{
	a_releaseToken = 0;
	a_keepaliveSubmission = {};
	if (!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive()) {
		return false;
	}
	std::unique_lock lock(vrPostLoadCompositorHoldMutex);
	auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	const auto quarantineCurrentCycle = [&](bool a_resetHold = true) {
		QuarantineVRPostLoadCompositorCycleLocked(a_compositorCycleToken);
		if (a_resetHold)
			FinishVRInitialLoadPresentationProtectionLocked(true);
		a_keepaliveSubmission.quarantine = true;
		return true;
	};
	const auto hasIncompatibleOccupancyForFailOpen = [&]() {
		if (a_compositorCycleToken == 0) {
			return vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask != 0;
		}
		if (vrPostLoadCompositorKeepaliveOccupiedCycleToken !=
			a_compositorCycleToken) {
			return false;
		}

		// A fallback cannot be visually identical to black. Finish that exact
		// compositor cycle without introducing different peer content. Unknown
		// ordinary submits remain eligible for their matching pass-through peer
		// while Main/Loading menu owns presentation.
		if (vrPostLoadCompositorKeepaliveOccupiedEyeMask != 0) {
			return true;
		}

		const uint32_t releaseMask =
			vrPostLoadCompositorReleaseOccupiedEyeMask & 0x3u;
		if (releaseMask == 0)
			return false;
		if (releaseMask != 0x3u)
			return true;
		return vrPostLoadCompositorReleaseOccupiedEpoch[0] == 0 ||
		       vrPostLoadCompositorReleaseOccupiedEpoch[0] !=
		           vrPostLoadCompositorReleaseOccupiedEpoch[1];
	};
	const auto resetAndFailOpen = [&]() {
		const bool quarantine = hasIncompatibleOccupancyForFailOpen();
		if (quarantine)
			return quarantineCurrentCycle();
		FinishVRInitialLoadPresentationProtectionLocked();
		return false;
	};
	if (holdState == VRPostLoadCompositorHoldState::Idle) {
		return resetAndFailOpen();
	}

	if (!globals::game::isVR ||
		IsSubmitStageDeviceLost() ||
		IsOpenCompositeUpscalingBlocked() ||
		IsRenderDocUpscalingBlocked() ||
		(a_eye != vr::Eye_Left && a_eye != vr::Eye_Right)) {
		return resetAndFailOpen();
	}

	auto* state = globals::state;
	if (!state)
		return resetAndFailOpen();
	if (!a_texture ||
		!a_texture->handle ||
		a_texture->eType != vr::TextureType_DirectX) {
		return resetAndFailOpen();
	}

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
	const auto resetCandidateStability = [&]() {
		vrPostLoadCompositorHoldCandidateStableFrame.store(
			0,
			std::memory_order_release);
		vrPostLoadCompositorHoldCandidateStableFrameCount.store(
			0,
			std::memory_order_release);
	};
	const auto resetCandidateEvidence = [&]() {
		vrPostLoadCompositorHoldCandidateEyeMaskState.store(
			0,
			std::memory_order_release);
		for (auto& identity : vrPostLoadCompositorHoldCandidateTextureIdentity)
			identity.store(0, std::memory_order_release);
		resetCandidateStability();
	};
	auto* sourceTexture = static_cast<ID3D11Texture2D*>(a_texture->handle);
	const vr::VRTextureBounds_t framebufferEyeBounds{
		eyeIndex == 0u ? 0.0f : 0.5f,
		0.0f,
		eyeIndex == 0u ? 0.5f : 1.0f,
		1.0f
	};
	const auto makeFramebufferSubmitTexture =
		[&](ID3D11Texture2D* a_framebuffer) {
			vr::Texture_t texture{};
			texture.handle = a_framebuffer;
			texture.eType = vr::TextureType_DirectX;
			texture.eColorSpace = a_texture->eColorSpace;
			return texture;
		};
	const uint32_t peerEyeBit = 1u << (eyeIndex ^ 1u);
	const auto hasNonKeepalivePeerInCurrentCycle = [&]() {
		if (a_compositorCycleToken == 0) {
			return (vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask &
					   peerEyeBit) != 0;
		}
		if (vrPostLoadCompositorKeepaliveOccupiedCycleToken !=
			a_compositorCycleToken) {
			return false;
		}
		const uint32_t nonKeepalivePeerMask =
			vrPostLoadCompositorReleaseOccupiedEyeMask |
			vrPostLoadCompositorUnknownOccupiedEyeMask;
		return (nonKeepalivePeerMask & peerEyeBit) != 0;
	};

	const auto suppressWithKeepalive =
		[&](const vr::Texture_t* a_blackCandidate = nullptr,
			const vr::VRTextureBounds_t* a_blackCandidateBounds = nullptr) {
			if (hasNonKeepalivePeerInCurrentCycle())
				return quarantineCurrentCycle(false);
			if (!a_blackCandidate) {
				a_blackCandidate = a_texture;
				a_blackCandidateBounds = a_bounds;
			}
			const uint64_t keepaliveEpoch =
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
			if (PrepareVRPostLoadCompositorKeepaliveLocked(
					a_blackCandidate,
					a_blackCandidateBounds,
					a_compositorCycleToken,
					a_keepaliveSubmission)) {
				return true;
			}

			// Without a real compositor submission, holding would reintroduce the
			// SteamVR waiting-room dropout. Check device removal outside the hold
			// mutex, then fail open without clobbering a concurrently newer epoch.
			lock.unlock();
			(void)MarkSubmitStageDeviceLostIfDeviceRemoved(
				"post-load compositor candidate black clear");
			lock.lock();
			if (vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire) ==
				keepaliveEpoch) {
				return resetAndFailOpen();
			}

			// A concurrent reset/arm superseded the candidate that reached this
			// hook. Do not let that stale candidate bypass the newer active hold.
			const auto currentHoldState =
				static_cast<VRPostLoadCompositorHoldState>(
					vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
			if (hasNonKeepalivePeerInCurrentCycle())
				return quarantineCurrentCycle(false);
			const bool newerHoldCanOwnBlack =
				(currentHoldState == VRPostLoadCompositorHoldState::Armed ||
					currentHoldState == VRPostLoadCompositorHoldState::Holding) &&
				!IsMainMenuContextActive() &&
				!IsLoadingMenuContextActive() &&
				!IsNonLoadingVRMenuPresentationContextActive();
			if (newerHoldCanOwnBlack) {
				auto* currentRenderer = globals::game::renderer;
				if (currentRenderer) {
					auto& currentFramebuffer =
						currentRenderer->GetRuntimeData().renderTargets
							[RE::RENDER_TARGETS::kVR_FRAMEBUFFER];
					if (currentFramebuffer.texture) {
						auto currentFramebufferSubmit =
							makeFramebufferSubmitTexture(
								REX::W32::AsReal(currentFramebuffer.texture));
						if (PrepareVRPostLoadCompositorKeepaliveLocked(
								&currentFramebufferSubmit,
								&framebufferEyeBounds,
								a_compositorCycleToken,
								a_keepaliveSubmission)) {
							return true;
						}
					}
				}

				// A real submission cannot be produced for the newer epoch either.
				// Abort it explicitly before failing open; leaving it active while
				// this stale call escapes would violate the hold contract.
				return resetAndFailOpen();
			} else if (
				currentHoldState == VRPostLoadCompositorHoldState::ReleaseScheduled) {
				// Never add black to a newer epoch that may already have submitted
				// one of its proven vendor eyes. Quarantine the remaining exact
				// OpenVR cycle, then fail open on the next WaitGetPoses boundary.
				return quarantineCurrentCycle(false);
			}
			return false;
		};

	// The source Main/Loading menu owns a valid fade. If either reappears after
	// the hold has started, it belongs to another load or door transition and
	// must remain under the established transition controller.
	if (IsMainMenuContextActive()) {
		if (hasIncompatibleOccupancyForFailOpen())
			return quarantineCurrentCycle(false);
		if (holdState != VRPostLoadCompositorHoldState::Armed)
			return resetAndFailOpen();
		return false;
	}
	if (IsLoadingMenuContextActive()) {
		if (hasIncompatibleOccupancyForFailOpen())
			return quarantineCurrentCycle(false);
		if (holdState != VRPostLoadCompositorHoldState::Armed)
			return resetAndFailOpen();
		return false;
	}
	if (IsNonLoadingVRMenuPresentationContextActive()) {
		if (hasIncompatibleOccupancyForFailOpen())
			return quarantineCurrentCycle(false);
		if (holdState == VRPostLoadCompositorHoldState::Armed &&
			!vrPostLoadCompositorHoldLoadingMenuClosed.load(
				std::memory_order_acquire)) {
			// kPreLoadGame can arrive while Skyrim's Journal/Load menu still owns
			// presentation. Preserve the pending save-load epoch without replacing
			// that menu or starting the post-close deadline window early.
			return false;
		}
		return resetAndFailOpen();
	}
	if (!vrPostLoadCompositorHoldLoadingMenuClosed.load(
			std::memory_order_acquire)) {
		if (hasIncompatibleOccupancyForFailOpen())
			return quarantineCurrentCycle(false);
		return false;
	}

	if (holdState == VRPostLoadCompositorHoldState::Completed) {
		// OpenVR, not the game-frame counter, owns Submit-cycle deduplication.
		// Fail open after the stereo release so a stalled game counter cannot
		// recreate a no-submit gap; a same-cycle duplicate is reported by OpenVR
		// as AlreadySubmitted.
		return resetAndFailOpen();
	}

	uint32_t holdStartFrame =
		vrPostLoadCompositorHoldStartFrame.load(std::memory_order_acquire);
	uint64_t holdStartTickMs =
		vrPostLoadCompositorHoldStartTickMs.load(std::memory_order_acquire);
	const uint64_t currentTickMs = ::GetTickCount64();
	if (holdStartFrame == 0) {
		holdStartFrame = currentFrame;
		if (holdStartTickMs == 0)
			holdStartTickMs = currentTickMs;
		vrPostLoadCompositorHoldStartFrame.store(holdStartFrame, std::memory_order_release);
		vrPostLoadCompositorHoldStartTickMs.store(
			holdStartTickMs,
			std::memory_order_release);
		vrPostLoadCompositorHoldState.store(
			static_cast<uint32_t>(VRPostLoadCompositorHoldState::Holding),
			std::memory_order_release);
		holdState = VRPostLoadCompositorHoldState::Holding;
	}

	const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
	const auto runtimeMethod = GetRuntimeUpscaleMethod();
	if (!IsVendorUpscalingMethod(configuredMethod)) {
		const uint64_t awaitingSyncEpoch =
			vrPostLoadCompositorHoldAwaitingSyncEpoch.load(std::memory_order_acquire);
		if (awaitingSyncEpoch != 0 &&
			awaitingSyncEpoch ==
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire)) {
			return suppressWithKeepalive();
		}
		return resetAndFailOpen();
	}

	if (holdState == VRPostLoadCompositorHoldState::ReleaseScheduled) {
		const uint64_t releasedState =
			vrPostLoadCompositorHoldReleasedEyeMaskState.load(std::memory_order_acquire);
		const uint64_t releaseAttemptState =
			vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.load(std::memory_order_acquire);
		const bool staleStereoRelease =
			(static_cast<uint32_t>(releasedState) & 0x3u) != 0 &&
			static_cast<uint32_t>(releasedState >> 32) != currentFrame;
		if (staleStereoRelease) {
			// A past game frame cannot prove a current compositor-cycle pair.
			// Keep the staged contract, but retry both eyes from an empty cycle.
			vrPostLoadCompositorHoldReleasedEyeMaskState.store(
				0,
				std::memory_order_release);
			vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(
				0,
				std::memory_order_release);
		}
		if ((static_cast<uint32_t>(releaseAttemptState) & 0x3u) != 0 &&
			static_cast<uint32_t>(releaseAttemptState >> 32) != currentFrame) {
			// AlreadySubmitted does not deliver our candidate. Forget only the
			// stale attempt so the same proven identity can retry in the next
			// game/OpenVR cycle instead of being mistaken for a release.
			vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(
				0,
				std::memory_order_release);
		}
	}

	if (!a_bounds) {
		const uint32_t releasedMask =
			ReadFrameEyeMaskState(
				vrPostLoadCompositorHoldReleasedEyeMaskState,
				currentFrame);
		if (releasedMask != 0) {
			return quarantineCurrentCycle();
		}
		return suppressWithKeepalive();
	}

	const uintptr_t sourceIdentity = GetCOMIdentityAddress(sourceTexture);
	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);
	const bool textureLayoutValid =
		sourceDesc.ArraySize == 1 &&
		sourceDesc.MipLevels == 1 &&
		sourceDesc.SampleDesc.Count == 1;

	const bool renderScaleTargetRelevant =
		IsVRRenderScaleCurrentOrTargetRelevant(*this);
	const bool renderScaleActive =
		IsVRRenderScaleModeLatched() &&
		IsPresentationUpscalingActive();
	const bool fixedVendorActive =
		!renderScaleTargetRelevant &&
		IsVRFixedVendorRuntimeStableForPostLoad(*this);
	const bool nativeRuntimeActive =
		!renderScaleTargetRelevant &&
		!IsVendorUpscalingMethod(runtimeMethod);

	const bool completedCurrentWorldFrame =
		HasCompletedVRWorldFrameAfterLatestLoad(state) &&
		state->lastWorldRenderFrame == currentFrame &&
		state->lastCompletedWorldRenderFrame == currentFrame;
	const bool maskRepairDeferred =
		ShouldDeferVRLoadingPresentationMaskRepair(*this, state);
	// Evaluate lifecycle ownership independently from the mask-repair gate. An
	// exact candidate belonging to the stabilizing render-scale contract may be
	// the evidence that completes that repair; ordinary fixed/native releases
	// must still wait for it.
	const bool releaseLifecycleReady =
		VRVendorRelatchPolicy::IsLoadingPresentationReleaseReady({
			.engineSaveLoadActivityActive =
				state->IsEngineSaveLoadActivityActive(),
			.statePostLoadResetPending = state->pendingPostLoadRuntimeReset,
			.hmdClearMaskDeferred = false,
			.upscalingPostLoadResetPending =
				postLoadRuntimeResetPending.load(std::memory_order_acquire),
			.renderTargetRecreatePending =
				pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire),
			.renderTargetRecreateInProgress =
				perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire),
			.upscalingTransitionPending = HasPendingVRUpscalingTransition(),
			.stabilizerSyncScheduled =
				pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0,
			.stabilizerSyncUnresolved =
				HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this),
		});
	const bool ordinaryReleaseSafetyReady =
		releaseLifecycleReady &&
		!maskRepairDeferred;
	bool fixedCandidate = false;
	bool renderScaleVendorCandidate = false;
	bool fixedSubmitStageVendorCandidate = false;
	bool nativeCandidate = false;
	bool inactiveContractNativeCandidate = false;
	bool exactStabilizingRenderScaleCandidate = false;
	bool exactStabilizingInactiveFixedSubmitCandidate = false;
	uint32_t candidateGeneration = 0;
	const auto& resolutionPlan = GetRuntimeResolutionPlan();
	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto& applied = transition.applied;
	const auto& stable = transition.stable;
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
	const bool controllerOwnsPublishedInactiveContract =
		(stabilizingInactiveContract || activeInactiveContract) &&
		applied.valid &&
		!applied.active &&
		applied.transitionEpoch != 0 &&
		transition.targetEpoch == applied.transitionEpoch &&
		applied.renderEyeWidth == applied.displayEyeWidth &&
		applied.renderEyeHeight == applied.displayEyeHeight;
	const auto isFixedCandidateContractExact =
		[&](const RuntimeResolutionPlan& a_plan) {
			const uint32_t expectedWidth = ClampPositiveDimension(state->screenSize.x);
			const uint32_t expectedHeight = ClampPositiveDimension(state->screenSize.y);
			const uint32_t planWidth =
				ClampPositiveDimension(a_plan.finalOutputSize.x);
			const uint32_t planHeight =
				ClampPositiveDimension(a_plan.finalOutputSize.y);
			const uint32_t planRenderWidth =
				ClampPositiveDimension(a_plan.engineRenderSize.x);
			const uint32_t planRenderHeight =
				ClampPositiveDimension(a_plan.engineRenderSize.y);
			const bool currentWorldFrameComplete =
				HasCompletedVRWorldFrameAfterLatestLoad(state) &&
				state->frameCount == currentFrame &&
				state->lastWorldRenderFrame == currentFrame &&
				state->lastCompletedWorldRenderFrame == currentFrame;
			const bool currentReleaseSafetyReady =
				!IsMainMenuContextActive() &&
				!IsLoadingMenuContextActive() &&
				!IsNonLoadingVRMenuPresentationContextActive() &&
				!state->IsEngineSaveLoadActivityActive() &&
				!ShouldDeferVRLoadingPresentationMaskRepair(*this, state) &&
				!state->pendingPostLoadRuntimeReset &&
				!postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
				!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
				!perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) &&
				!HasPendingVRUpscalingTransition() &&
				!HasPendingVRVendorRuntimeReset(*this, runtimeMethod) &&
				pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) == 0 &&
				!HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this);
			return textureLayoutValid &&
		           currentWorldFrameComplete &&
		           currentReleaseSafetyReady &&
		           !IsSubmitStageDeviceLost() &&
		           !IsVRRenderScaleCurrentOrTargetRelevant(*this) &&
		           GetRuntimeUpscaleMethod() == runtimeMethod &&
		           GetConfiguredUpscaleMethodForTransition() == runtimeMethod &&
		           IsVRFixedVendorRuntimeStableForPostLoad(*this) &&
		           IsVendorUpscalingMethod(runtimeMethod) &&
		           IsVRFixedVendorResolutionPlanOwnerExact(
					   a_plan,
					   runtimeMethod) &&
		           !a_plan.menuContextActive &&
		           !a_plan.knownMenuContextActive &&
		           !a_plan.loadingMenuActive &&
		           !a_plan.perfModeRestartRequired &&
		           std::isfinite(a_plan.engineRenderSize.x) &&
		           std::isfinite(a_plan.engineRenderSize.y) &&
		           std::isfinite(a_plan.finalOutputSize.x) &&
		           std::isfinite(a_plan.finalOutputSize.y) &&
		           a_plan.engineRenderSize.x > 0.0f &&
		           a_plan.engineRenderSize.y > 0.0f &&
		           a_plan.finalOutputSize.x > 0.0f &&
		           a_plan.finalOutputSize.y > 0.0f &&
		           a_plan.engineRenderSize.x == static_cast<float>(planRenderWidth) &&
		           a_plan.engineRenderSize.y == static_cast<float>(planRenderHeight) &&
		           a_plan.finalOutputSize.x == static_cast<float>(planWidth) &&
		           a_plan.finalOutputSize.y == static_cast<float>(planHeight) &&
		           planWidth == expectedWidth &&
		           planHeight == expectedHeight &&
		           sourceDesc.Width == expectedWidth &&
		           sourceDesc.Height == expectedHeight &&
		           IsVRFixedVendorOutputSubmitTexture(*this, sourceTexture) &&
		           InputBoundsMatchCombinedStereoEye(a_bounds, eyeIndex);
		};
	fixedCandidate = isFixedCandidateContractExact(resolutionPlan);
	if (nativeRuntimeActive) {
		const uint32_t expectedWidth = ClampPositiveDimension(state->screenSize.x);
		const uint32_t expectedHeight = ClampPositiveDimension(state->screenSize.y);
		nativeCandidate =
			textureLayoutValid &&
			completedCurrentWorldFrame &&
			ordinaryReleaseSafetyReady &&
			configuredMethod == runtimeMethod &&
			resolutionPlan.owner == ResolutionOwner::Native &&
			!resolutionPlan.vendorMethod &&
			resolutionPlan.upscaleMethod == runtimeMethod &&
			!resolutionPlan.menuContextActive &&
			!resolutionPlan.knownMenuContextActive &&
			!resolutionPlan.loadingMenuActive &&
			!resolutionPlan.perfModeRestartRequired &&
			ClampPositiveDimension(resolutionPlan.engineRenderSize.x) == expectedWidth &&
			ClampPositiveDimension(resolutionPlan.engineRenderSize.y) == expectedHeight &&
			ClampPositiveDimension(resolutionPlan.finalOutputSize.x) == expectedWidth &&
			ClampPositiveDimension(resolutionPlan.finalOutputSize.y) == expectedHeight &&
			sourceDesc.Width == expectedWidth &&
			sourceDesc.Height == expectedHeight &&
			IsVRNativeEngineOutputSubmitTexture(sourceTexture) &&
			InputBoundsMatchCombinedStereoEye(a_bounds, eyeIndex);
	}

	if (!renderScaleActive &&
		a_presentationObservation &&
		a_presentationObservation->valid) {
		const bool exactNativePresentationObservation =
			a_presentationObservation->path ==
				VRRenderScalePresentationPath::NativeOriginal &&
			a_presentationObservation->frame == currentFrame &&
			a_presentationObservation->eyeIndex == eyeIndex &&
			a_presentationObservation->transitionEpoch ==
				applied.transitionEpoch &&
			a_presentationObservation->contractGeneration ==
				applied.contractGeneration &&
			a_presentationObservation->method == applied.method &&
			a_presentationObservation->inputWidth ==
				applied.displayEyeWidth &&
			a_presentationObservation->inputHeight ==
				applied.displayEyeHeight &&
			a_presentationObservation->expectedInputWidth ==
				applied.displayEyeWidth &&
			a_presentationObservation->expectedInputHeight ==
				applied.displayEyeHeight &&
			a_presentationObservation->outputWidth ==
				applied.displayEyeWidth &&
			a_presentationObservation->outputHeight ==
				applied.displayEyeHeight &&
			!a_presentationObservation->loadingOrMenuContext &&
			!a_presentationObservation->transitionCooldown;
		inactiveContractNativeCandidate =
			VRVendorRelatchPolicy::CanReleasePublishedInactiveContract({
				.controllerOwnsPublishedInactiveContract =
					controllerOwnsPublishedInactiveContract,
				.exactNativePresentationObservation =
					exactNativePresentationObservation,
				.releaseLifecycleReady = releaseLifecycleReady,
			});
	}

	if (textureLayoutValid &&
		completedCurrentWorldFrame &&
		releaseLifecycleReady &&
		renderScaleActive &&
		a_presentationObservation &&
		a_presentationObservation->valid) {
		const auto& boot = perfMode.GetBootSnapshot();
		const auto& output = vrIntermediateColorOut[eyeIndex];
		candidateGeneration = a_presentationObservation->contractGeneration;
		// Active is published only after a stereo vendor pair reaches OpenVR.
		// Admit the exact applied Stabilizing contract to this hold's existing
		// stereo proof so that pair can be released before the hard deadline.
		const bool exactAppliedContract =
			IsVRRenderScaleAppliedVendorContractExact(
				transition,
				boot,
				runtimeMethod) &&
			a_presentationObservation->transitionEpoch ==
				applied.transitionEpoch;
		const bool exactContract =
			configuredMethod == runtimeMethod &&
			candidateGeneration == boot.generation &&
			exactAppliedContract &&
			!HasPendingVRVendorRuntimeReset(*this, runtimeMethod) &&
			resolutionPlan.vendorMethod &&
			resolutionPlan.upscaleMethod == runtimeMethod &&
			resolutionPlan.owner == ResolutionOwner::VRRenderScaleMode &&
			!resolutionPlan.menuContextActive &&
			!resolutionPlan.knownMenuContextActive &&
			!resolutionPlan.loadingMenuActive &&
			!resolutionPlan.perfModeRestartRequired &&
			IsVRRenderScaleResolutionPlanExact(resolutionPlan, boot) &&
			output &&
			output->resource &&
			output->uav &&
			GetCOMIdentityAddress(output->resource.get()) == sourceIdentity &&
			output->desc.Width == boot.displayEyeWidth &&
			output->desc.Height == boot.displayEyeHeight &&
			output->desc.Format == sourceDesc.Format &&
			a_presentationObservation->frame == currentFrame &&
			a_presentationObservation->eyeIndex == eyeIndex &&
			a_presentationObservation->method == runtimeMethod &&
			a_presentationObservation->inputWidth == boot.renderEyeWidth &&
			a_presentationObservation->inputHeight == boot.renderEyeHeight &&
			a_presentationObservation->expectedInputWidth == boot.renderEyeWidth &&
			a_presentationObservation->expectedInputHeight == boot.renderEyeHeight &&
			a_presentationObservation->outputWidth == boot.displayEyeWidth &&
			a_presentationObservation->outputHeight == boot.displayEyeHeight &&
			!a_presentationObservation->loadingOrMenuContext &&
			!a_presentationObservation->transitionCooldown &&
			sourceDesc.Width == boot.displayEyeWidth &&
			sourceDesc.Height == boot.displayEyeHeight &&
			InputBoundsMatchFullTexture(a_bounds);
		renderScaleVendorCandidate =
			exactContract &&
			a_presentationObservation->path ==
				VRRenderScalePresentationPath::VendorEvaluated;
		exactStabilizingRenderScaleCandidate =
			renderScaleVendorCandidate &&
			transition.state == VRRenderScaleTransitionState::Stabilizing;
	}
	if (textureLayoutValid &&
		completedCurrentWorldFrame &&
		releaseLifecycleReady &&
		fixedVendorActive &&
		a_presentationObservation &&
		a_presentationObservation->valid) {
		const uint32_t combinedRenderWidth =
			ClampPositiveDimension(resolutionPlan.engineRenderSize.x);
		const uint32_t renderEyeWidth =
			std::max<uint32_t>(1u, combinedRenderWidth / 2u);
		const uint32_t renderEyeHeight =
			ClampPositiveDimension(resolutionPlan.engineRenderSize.y);
		const uint32_t combinedDisplayWidth =
			ClampPositiveDimension(resolutionPlan.finalOutputSize.x);
		const uint32_t displayEyeWidth =
			std::max<uint32_t>(1u, combinedDisplayWidth / 2u);
		const uint32_t displayEyeHeight =
			ClampPositiveDimension(resolutionPlan.finalOutputSize.y);
		const auto& output = vrIntermediateColorOut[eyeIndex];
		fixedSubmitStageVendorCandidate =
			(combinedRenderWidth & 1u) == 0 &&
			(combinedDisplayWidth & 1u) == 0 &&
			combinedRenderWidth == renderEyeWidth * 2u &&
			combinedDisplayWidth == displayEyeWidth * 2u &&
			configuredMethod == runtimeMethod &&
			!HasPendingVRVendorRuntimeReset(*this, runtimeMethod) &&
			IsVRFixedVendorResolutionPlanOwnerExact(
				resolutionPlan,
				runtimeMethod) &&
			!resolutionPlan.menuContextActive &&
			!resolutionPlan.knownMenuContextActive &&
			!resolutionPlan.loadingMenuActive &&
			!resolutionPlan.perfModeRestartRequired &&
			ClampPositiveDimension(state->screenSize.x) ==
				combinedDisplayWidth &&
			ClampPositiveDimension(state->screenSize.y) ==
				displayEyeHeight &&
			output &&
			output->resource &&
			output->uav &&
			GetCOMIdentityAddress(output->resource.get()) == sourceIdentity &&
			output->desc.Width == displayEyeWidth &&
			output->desc.Height == displayEyeHeight &&
			output->desc.Format == sourceDesc.Format &&
			sourceDesc.Width == displayEyeWidth &&
			sourceDesc.Height == displayEyeHeight &&
			a_presentationObservation->path ==
				VRRenderScalePresentationPath::VendorEvaluated &&
			a_presentationObservation->frame == currentFrame &&
			a_presentationObservation->eyeIndex == eyeIndex &&
			a_presentationObservation->method == runtimeMethod &&
			a_presentationObservation->inputWidth == renderEyeWidth &&
			a_presentationObservation->inputHeight == renderEyeHeight &&
			a_presentationObservation->expectedInputWidth == renderEyeWidth &&
			a_presentationObservation->expectedInputHeight == renderEyeHeight &&
			a_presentationObservation->outputWidth == displayEyeWidth &&
			a_presentationObservation->outputHeight == displayEyeHeight &&
			!a_presentationObservation->loadingOrMenuContext &&
			!a_presentationObservation->transitionCooldown &&
			InputBoundsMatchFullTexture(a_bounds);
		exactStabilizingInactiveFixedSubmitCandidate =
			fixedSubmitStageVendorCandidate &&
			stabilizingInactiveContract &&
			controllerOwnsPublishedInactiveContract &&
			a_presentationObservation->transitionEpoch ==
				applied.transitionEpoch;
	}
	const bool renderScaleReleaseSafetyReady =
		releaseLifecycleReady &&
		(!maskRepairDeferred || exactStabilizingRenderScaleCandidate);
	const bool fixedSubmitStageReleaseSafetyReady =
		releaseLifecycleReady &&
		(!maskRepairDeferred ||
			exactStabilizingInactiveFixedSubmitCandidate);
	const bool submitStageVendorCandidate =
		renderScaleVendorCandidate || fixedSubmitStageVendorCandidate;
	const bool submitStageReleaseSafetyReady =
		renderScaleVendorCandidate ?
			renderScaleReleaseSafetyReady :
			fixedSubmitStageReleaseSafetyReady;

	if (fixedCandidate) {
		// Revalidate and repair on every eye submission. A compositor that
		// interleaves right-eye rendering between Submit calls must not reuse
		// the left call's earlier proof for the shared stereo framebuffer.
		winrt::com_ptr<ID3D11Texture2D> candidateLifetime;
		if (FAILED(sourceTexture->QueryInterface(
				IID_PPV_ARGS(candidateLifetime.put()))) ||
			!candidateLifetime) {
			fixedCandidate = false;
		} else {
			const uint64_t repairEpoch =
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
			const uint32_t repairRenderWidth =
				ClampPositiveDimension(resolutionPlan.engineRenderSize.x);
			const uint32_t repairRenderHeight =
				ClampPositiveDimension(resolutionPlan.engineRenderSize.y);
			lock.unlock();
			const bool repaired =
				TryRepairVRPostLoadFixedCompositorCandidate(
					candidateLifetime.get(),
					sourceDesc,
					runtimeMethod,
					currentFrame,
					repairRenderWidth,
					repairRenderHeight);
			lock.lock();

			const auto& currentPlan = GetRuntimeResolutionPlan();
			const uint64_t currentEpoch =
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
			const auto currentHoldState =
				static_cast<VRPostLoadCompositorHoldState>(
					vrPostLoadCompositorHoldState.load(
						std::memory_order_acquire));
			if (currentEpoch != repairEpoch) {
				if (hasNonKeepalivePeerInCurrentCycle())
					return quarantineCurrentCycle(false);
				const bool newerHoldCanOwnBlack =
					(currentHoldState == VRPostLoadCompositorHoldState::Armed ||
						currentHoldState == VRPostLoadCompositorHoldState::Holding) &&
					!IsMainMenuContextActive() &&
					!IsLoadingMenuContextActive() &&
					!IsNonLoadingVRMenuPresentationContextActive();
				if (newerHoldCanOwnBlack) {
					auto* currentRenderer = globals::game::renderer;
					if (currentRenderer) {
						auto& currentFramebuffer =
							currentRenderer->GetRuntimeData().renderTargets
								[RE::RENDER_TARGETS::kVR_FRAMEBUFFER];
						if (currentFramebuffer.texture) {
							// Suppress the stale candidate with the newer
							// renderer framebuffer cleared to black. Its next
							// hook call evaluates the new epoch from the top.
							auto currentFramebufferSubmit =
								makeFramebufferSubmitTexture(
									REX::W32::AsReal(currentFramebuffer.texture));
							return suppressWithKeepalive(
								&currentFramebufferSubmit,
								&framebufferEyeBounds);
						}
					}
				}
				if (currentHoldState ==
					VRPostLoadCompositorHoldState::ReleaseScheduled) {
					// The newer epoch may already own one compositor eye.
					// Joining it with black or a stale candidate is never a
					// coherent fallback in this exact compositor cycle.
					return quarantineCurrentCycle(false);
				}
				// Loading/MainMenu owns its fade, and an idle/completed newer
				// epoch needs no stale repair decision.
				if (hasIncompatibleOccupancyForFailOpen())
					return quarantineCurrentCycle(false);
				return false;
			}
			if (currentEpoch == repairEpoch &&
				(IsMainMenuContextActive() ||
					IsLoadingMenuContextActive() ||
					IsNonLoadingVRMenuPresentationContextActive())) {
				// Preserve the ordinary menu-owner policy if a menu opens
				// during the unlocked D3D repair.
				return resetAndFailOpen();
			}
			if (currentHoldState == VRPostLoadCompositorHoldState::Completed) {
				return resetAndFailOpen();
			}
			holdState = currentHoldState;
			const bool holdUnchanged =
				currentHoldState != VRPostLoadCompositorHoldState::Idle &&
				globals::state == state &&
				isFixedCandidateContractExact(currentPlan) &&
				currentPlan.engineRenderSize.x ==
					static_cast<float>(repairRenderWidth) &&
				currentPlan.engineRenderSize.y ==
					static_cast<float>(repairRenderHeight);
			if (!holdUnchanged) {
				fixedCandidate = false;
			}

			if (!holdUnchanged || !repaired) {
				fixedCandidate = false;
			} else {
				for (uint32_t repairedEye = 0; repairedEye < 2; ++repairedEye) {
					vrPostLoadCompositorHoldFixedRepair.textureIdentity[repairedEye].store(
						sourceIdentity,
						std::memory_order_release);
					vrPostLoadCompositorHoldFixedRepair.method[repairedEye].store(
						static_cast<uint32_t>(runtimeMethod),
						std::memory_order_release);
					vrPostLoadCompositorHoldFixedRepair.generation[repairedEye].store(
						0,
						std::memory_order_release);
				}
				vrPostLoadCompositorHoldFixedRepair.eyeMaskState.store(
					(static_cast<uint64_t>(currentFrame) << 32) | 0x3u,
					std::memory_order_release);
			}
		}
	}

	const auto consumeRepairEvidence =
		[&](VRPostLoadHMDMaskRepairEvidence& a_evidence,
			uint32_t a_generation) {
			const uint64_t repairState =
				a_evidence.eyeMaskState.load(std::memory_order_acquire);
			if (static_cast<uint32_t>(repairState >> 32) != currentFrame ||
				(static_cast<uint32_t>(repairState) & (1u << eyeIndex)) == 0) {
				return false;
			}

			const uintptr_t repairIdentity =
				a_evidence.textureIdentity[eyeIndex].load(std::memory_order_acquire);
			const auto repairMethod = static_cast<UpscaleMethod>(
				a_evidence.method[eyeIndex].load(std::memory_order_acquire));
			const uint32_t repairGeneration =
				a_evidence.generation[eyeIndex].load(std::memory_order_acquire);
			if (repairIdentity == 0 ||
				repairMethod != runtimeMethod ||
				repairGeneration != a_generation) {
				return false;
			}

			return repairIdentity == sourceIdentity;
		};

	const uint32_t releaseFrame =
		vrPostLoadCompositorHoldReleaseFrame.load(std::memory_order_acquire);
	const bool currentCycleAlreadyContainsKeepalive =
		a_compositorCycleToken != 0 &&
		vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
			a_compositorCycleToken &&
		(vrPostLoadCompositorKeepaliveOccupiedEyeMask & 0x3u) != 0;
	if (holdState == VRPostLoadCompositorHoldState::ReleaseScheduled &&
		currentCycleAlreadyContainsKeepalive) {
		// Never mix a repaired vendor release with black accepted earlier in the
		// same WaitGetPoses cycle. Keep both eyes black and retry next cycle.
		return suppressWithKeepalive();
	}
	if (holdState == VRPostLoadCompositorHoldState::ReleaseScheduled &&
		a_compositorCycleToken == 0) {
		// A stereo release needs an exact WaitGetPoses boundary. Continue the
		// real black keepalive until the first verifiable compositor cycle.
		return suppressWithKeepalive();
	}
	if (holdState == VRPostLoadCompositorHoldState::ReleaseScheduled &&
		releaseFrame != 0 &&
		currentFrame < releaseFrame) {
		return suppressWithKeepalive();
	}
	if (holdState == VRPostLoadCompositorHoldState::ReleaseScheduled &&
		releaseFrame != 0 &&
		currentFrame >= releaseFrame) {
		const bool expectedSubmitStage =
			vrPostLoadCompositorHoldReleaseSubmitStage.load(std::memory_order_acquire);
		const auto expectedMethod = static_cast<UpscaleMethod>(
			vrPostLoadCompositorHoldReleaseMethod.load(std::memory_order_acquire));
		const uint32_t expectedGeneration =
			vrPostLoadCompositorHoldReleaseGeneration.load(std::memory_order_acquire);
		const uint32_t releasedMask =
			ReadFrameEyeMaskState(
				vrPostLoadCompositorHoldReleasedEyeMaskState,
				currentFrame);
		const uint32_t releaseAttemptMask =
			ReadFrameEyeMaskState(
				vrPostLoadCompositorHoldReleaseAttemptEyeMaskState,
				currentFrame);
		const uint32_t eyeBit = 1u << eyeIndex;
		const uint32_t releasePeerEyeBit = 1u << (eyeIndex ^ 1u);
		const uint64_t currentReleaseEpoch =
			vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
		const bool incompatibleReleasePeer =
			vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
				a_compositorCycleToken &&
			(((vrPostLoadCompositorUnknownOccupiedEyeMask & releasePeerEyeBit) != 0) ||
				((vrPostLoadCompositorReleaseOccupiedEyeMask & releasePeerEyeBit) != 0 &&
					vrPostLoadCompositorReleaseOccupiedEpoch[eyeIndex ^ 1u] !=
						currentReleaseEpoch));
		if (incompatibleReleasePeer) {
			// A release eye already accepted for this same epoch is the normal
			// first half of stereo handoff. Any other peer provenance belongs
			// to a different presentation and must finish this cycle alone.
			return quarantineCurrentCycle(false);
		}

		const bool expectedNative = !IsVendorUpscalingMethod(expectedMethod);
		const bool expectedNativePresentation =
			!expectedSubmitStage &&
			(expectedNative || inactiveContractNativeCandidate);
		auto& repairEvidence =
			expectedSubmitStage ?
				vrPostLoadCompositorHoldSubmitRepair :
				vrPostLoadCompositorHoldFixedRepair;
		const bool repairProven =
			expectedNativePresentation || consumeRepairEvidence(
											  repairEvidence,
											  expectedGeneration);
		const uint32_t sourceFormat = static_cast<uint32_t>(sourceDesc.Format);
		const uint32_t sourceColorSpace =
			static_cast<uint32_t>(a_texture->eColorSpace);
		const bool stagedCandidateMatches =
			vrPostLoadCompositorHoldCandidateTextureIdentity[eyeIndex].load(
				std::memory_order_acquire) == sourceIdentity &&
			vrPostLoadCompositorHoldCandidateTextureFormat.load(
				std::memory_order_acquire) == sourceFormat &&
			vrPostLoadCompositorHoldCandidateColorSpace.load(
				std::memory_order_acquire) == sourceColorSpace;
		const bool pathReleaseSafetyReady =
			expectedSubmitStage ?
				submitStageReleaseSafetyReady :
			inactiveContractNativeCandidate ?
				releaseLifecycleReady :
				ordinaryReleaseSafetyReady;
		const bool safeCandidate =
			pathReleaseSafetyReady &&
			expectedMethod == runtimeMethod &&
			stagedCandidateMatches &&
			repairProven &&
			(expectedSubmitStage ?
					(candidateGeneration == expectedGeneration &&
						submitStageVendorCandidate) :
					(expectedNativePresentation ?
							(nativeCandidate || inactiveContractNativeCandidate) :
							fixedCandidate));
		if (safeCandidate) {
			if (TryRecordFrameEyeMaskState(
					vrPostLoadCompositorHoldReleaseAttemptEyeMaskState,
					currentFrame,
					eyeIndex)) {
				a_releaseToken = currentReleaseEpoch;
				return false;
			}
			if (((releasedMask | releaseAttemptMask) & eyeBit) != 0) {
				// A duplicate may belong to a later OpenVR cycle while Skyrim's
				// frame counter is stalled. Submit the same proven candidate and
				// let OpenVR return AlreadySubmitted for a true same-cycle call.
				a_releaseToken = currentReleaseEpoch;
				return false;
			}
			return suppressWithKeepalive();
		}

		// Once one eye has reached the compositor, suppressing its peer would
		// create a persistent stereo mismatch. Quarantine the remainder of this
		// exact cycle, then fail open coherently after WaitGetPoses advances.
		if (releasedMask != 0)
			return quarantineCurrentCycle();

		vrPostLoadCompositorHoldReleaseFrame.store(0, std::memory_order_release);
		vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(0, std::memory_order_release);
		vrPostLoadCompositorHoldReleasedEyeMaskState.store(0, std::memory_order_release);
		resetCandidateEvidence();
		vrPostLoadCompositorHoldState.store(
			static_cast<uint32_t>(VRPostLoadCompositorHoldState::Holding),
			std::memory_order_release);
		return suppressWithKeepalive();
	}

	const bool candidate =
		(renderScaleReleaseSafetyReady &&
			renderScaleActive &&
			renderScaleVendorCandidate) ||
		(fixedSubmitStageReleaseSafetyReady &&
			fixedVendorActive &&
			fixedSubmitStageVendorCandidate) ||
		(ordinaryReleaseSafetyReady &&
			fixedVendorActive &&
			fixedCandidate) ||
		(ordinaryReleaseSafetyReady &&
			nativeRuntimeActive &&
			nativeCandidate) ||
		inactiveContractNativeCandidate;
	if (!candidate) {
		const uint32_t stableFrame =
			vrPostLoadCompositorHoldCandidateStableFrame.load(
				std::memory_order_acquire);
		if (ElapsedFrames(stableFrame, currentFrame) > 1u) {
			resetCandidateStability();
		}
		return suppressWithKeepalive();
	}

	const bool submitStageCandidate =
		renderScaleVendorCandidate || fixedSubmitStageVendorCandidate;
	const uint32_t candidateContractGeneration =
		renderScaleVendorCandidate ? candidateGeneration : 0u;
	auto& repairEvidence =
		submitStageCandidate ?
			vrPostLoadCompositorHoldSubmitRepair :
			vrPostLoadCompositorHoldFixedRepair;
	if (!nativeCandidate &&
		!inactiveContractNativeCandidate &&
		!consumeRepairEvidence(
			repairEvidence,
			candidateContractGeneration)) {
		return suppressWithKeepalive();
	}

	const uint32_t existingCandidateMask =
		ReadFrameEyeMaskState(
			vrPostLoadCompositorHoldCandidateEyeMaskState,
			currentFrame);
	const uint32_t sourceFormat = static_cast<uint32_t>(sourceDesc.Format);
	const uint32_t sourceColorSpace = static_cast<uint32_t>(a_texture->eColorSpace);
	if (existingCandidateMask == 0) {
		const uint32_t stableFrameCount =
			vrPostLoadCompositorHoldCandidateStableFrameCount.load(
				std::memory_order_acquire);
		const bool stableContractMatches =
			stableFrameCount == 0 ||
			(static_cast<UpscaleMethod>(
				 vrPostLoadCompositorHoldCandidateMethod.load(
					 std::memory_order_acquire)) == runtimeMethod &&
				vrPostLoadCompositorHoldCandidateGeneration.load(
					std::memory_order_acquire) == candidateContractGeneration &&
				vrPostLoadCompositorHoldCandidateSubmitStage.load(
					std::memory_order_acquire) == submitStageCandidate &&
				vrPostLoadCompositorHoldCandidateTextureFormat.load(
					std::memory_order_acquire) == sourceFormat &&
				vrPostLoadCompositorHoldCandidateColorSpace.load(
					std::memory_order_acquire) == sourceColorSpace);
		if (!stableContractMatches) {
			resetCandidateStability();
		}
		vrPostLoadCompositorHoldCandidateMethod.store(
			static_cast<uint32_t>(runtimeMethod),
			std::memory_order_release);
		vrPostLoadCompositorHoldCandidateGeneration.store(
			candidateContractGeneration,
			std::memory_order_release);
		vrPostLoadCompositorHoldCandidateSubmitStage.store(
			submitStageCandidate,
			std::memory_order_release);
		vrPostLoadCompositorHoldCandidateTextureFormat.store(
			sourceFormat,
			std::memory_order_release);
		vrPostLoadCompositorHoldCandidateColorSpace.store(
			sourceColorSpace,
			std::memory_order_release);
	} else if (
		static_cast<UpscaleMethod>(
			vrPostLoadCompositorHoldCandidateMethod.load(std::memory_order_acquire)) !=
			runtimeMethod ||
		vrPostLoadCompositorHoldCandidateGeneration.load(std::memory_order_acquire) !=
			candidateContractGeneration ||
		vrPostLoadCompositorHoldCandidateSubmitStage.load(std::memory_order_acquire) !=
			submitStageCandidate ||
		vrPostLoadCompositorHoldCandidateTextureFormat.load(std::memory_order_acquire) !=
			sourceFormat ||
		vrPostLoadCompositorHoldCandidateColorSpace.load(std::memory_order_acquire) !=
			sourceColorSpace) {
		resetCandidateEvidence();
		return suppressWithKeepalive();
	}

	if (!submitStageCandidate && existingCandidateMask != 0) {
		const uint32_t otherEyeIndex = eyeIndex ^ 1u;
		if ((existingCandidateMask & (1u << otherEyeIndex)) != 0 &&
			vrPostLoadCompositorHoldCandidateTextureIdentity[otherEyeIndex].load(
				std::memory_order_acquire) != sourceIdentity) {
			resetCandidateEvidence();
			return suppressWithKeepalive();
		}
	}
	vrPostLoadCompositorHoldCandidateTextureIdentity[eyeIndex].store(
		sourceIdentity,
		std::memory_order_release);

	const uint32_t candidateEyeMask =
		RecordFrameEyeMaskState(
			vrPostLoadCompositorHoldCandidateEyeMaskState,
			currentFrame,
			eyeIndex);
	if (candidateEyeMask == 0x3u) {
		const uint32_t previousStableFrame =
			vrPostLoadCompositorHoldCandidateStableFrame.load(
				std::memory_order_acquire);
		uint32_t stableFrameCount =
			vrPostLoadCompositorHoldCandidateStableFrameCount.load(
				std::memory_order_acquire);
		if (previousStableFrame != currentFrame) {
			stableFrameCount =
				previousStableFrame != 0 &&
						currentFrame == previousStableFrame + 1u ?
					stableFrameCount + 1u :
					1u;
			vrPostLoadCompositorHoldCandidateStableFrame.store(
				currentFrame,
				std::memory_order_release);
			vrPostLoadCompositorHoldCandidateStableFrameCount.store(
				stableFrameCount,
				std::memory_order_release);
		}
		const auto holdRoute = static_cast<VRPostLoadCompositorHoldRoute>(
			vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire));
		const uint32_t requiredStableStereoFrames =
			holdRoute == VRPostLoadCompositorHoldRoute::RenderTransition ?
				kVRRenderTransitionCompositorStableStereoFrames :
				kVRPostLoadCompositorStableStereoFrames;
		if (stableFrameCount < requiredStableStereoFrames)
			return suppressWithKeepalive();

		vrPostLoadCompositorHoldReleaseMethod.store(
			static_cast<uint32_t>(runtimeMethod),
			std::memory_order_release);
		vrPostLoadCompositorHoldReleaseGeneration.store(
			candidateContractGeneration,
			std::memory_order_release);
		vrPostLoadCompositorHoldReleaseSubmitStage.store(
			submitStageCandidate,
			std::memory_order_release);
		vrPostLoadCompositorHoldReleaseMutationEpoch.store(
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire),
			std::memory_order_release);
		vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(0, std::memory_order_release);
		vrPostLoadCompositorHoldReleasedEyeMaskState.store(0, std::memory_order_release);
		vrPostLoadCompositorHoldReleaseFrame.store(currentFrame + 1u, std::memory_order_release);
		vrPostLoadCompositorHoldState.store(
			static_cast<uint32_t>(VRPostLoadCompositorHoldState::ReleaseScheduled),
			std::memory_order_release);
	}

	return suppressWithKeepalive();
}

Upscaling::VRPostLoadCompositorKeepaliveDisposition
Upscaling::CompleteVRPostLoadCompositorSubmit(
	vr::EVREye a_eye,
	vr::EVRCompositorError a_result,
	uint64_t a_releaseToken,
	uint64_t a_keepaliveToken,
	uint64_t a_compositorCycleToken,
	uint64_t a_initialLoadProtectionEpochAtSubmitEntry)
{
	if (a_eye != vr::Eye_Left && a_eye != vr::Eye_Right)
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	const bool hasExplicitHoldToken =
		a_keepaliveToken != 0 || a_releaseToken != 0;
	if (a_initialLoadProtectionEpochAtSubmitEntry == 0 &&
		!hasExplicitHoldToken &&
		!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive()) {
		// Once the per-load presentation scope has drained, ordinary OpenVR submits
		// retain the RC141/RC145 path without compositor occupancy bookkeeping.
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
	const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
	const uint32_t eyeBit = 1u << eyeIndex;
	const auto beginExactCompositorCycle = [&]() {
		if (a_compositorCycleToken == 0 ||
			vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
				a_compositorCycleToken) {
			return;
		}

		vrPostLoadCompositorKeepaliveOccupiedCycleToken =
			a_compositorCycleToken;
		vrPostLoadCompositorKeepaliveOccupiedEyeMask = 0;
		vrPostLoadCompositorReleaseOccupiedEyeMask = 0;
		vrPostLoadCompositorUnknownOccupiedEyeMask = 0;
		vrPostLoadCompositorReleaseOccupiedEpoch.fill(0);
		vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask = 0;
		vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask = 0;
		vrPostLoadCompositorPrePoseCycleQuarantined.store(
			false,
			std::memory_order_release);
	};
	const auto quarantineCycle = [&]() {
		QuarantineVRPostLoadCompositorCycleLocked(a_compositorCycleToken);
	};
	const auto resultNeedsCycleQuarantine = [&]() {
		return a_result == vr::VRCompositorError_None ||
		       a_result == vr::VRCompositorError_AlreadySubmitted ||
		       a_result == vr::VRCompositorError_RequestFailed ||
		       a_result == vr::VRCompositorError_DoNotHaveFocus;
	};
	const uint64_t currentProtectionEpoch =
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire);
	const bool currentProtectionActive =
		vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire);
	const bool entryScopeStillCurrent =
		currentProtectionActive &&
		a_initialLoadProtectionEpochAtSubmitEntry != 0 &&
		a_initialLoadProtectionEpochAtSubmitEntry == currentProtectionEpoch;
	const uint64_t explicitHoldToken =
		a_keepaliveToken != 0 ? a_keepaliveToken : a_releaseToken;
	const bool explicitHoldTokenStillCurrent =
		currentProtectionActive &&
		explicitHoldToken != 0 &&
		explicitHoldToken == currentProtectionEpoch;
	if (!entryScopeStillCurrent && !explicitHoldTokenStillCurrent) {
		// Submit blocked outside this mutex. A menu, device, or lifecycle reset
		// may have invalidated its scope while OpenVR was executing. Preserve
		// only a short exact-cycle drain; never repopulate logical ownership.
		if (resultNeedsCycleQuarantine() &&
			(a_initialLoadProtectionEpochAtSubmitEntry != 0 ||
				explicitHoldToken != 0 ||
				currentProtectionActive)) {
			quarantineCycle();
		}
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}
	const bool tokenlessSubmitWasHoldRelevant =
		!hasExplicitHoldToken &&
		(entryScopeStillCurrent || IsVRPostLoadCompositorHoldActive());
	const auto recordAcceptedOccupancy = [&]() {
		if (a_result != vr::VRCompositorError_None &&
			a_result != vr::VRCompositorError_AlreadySubmitted) {
			return;
		}

		if (a_compositorCycleToken == 0) {
			// Pre-pose submissions have no exact cycle boundary, but known
			// black keepalive eyes may still pair safely. Keep their provenance
			// separate from release and unknown content until WaitGetPoses
			// establishes a verifiable cycle.
			const uint32_t knownMask =
				vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask;
			if (a_result == vr::VRCompositorError_AlreadySubmitted) {
				if ((knownMask & eyeBit) == 0)
					vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask |= eyeBit;
				return;
			}

			vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask &= ~eyeBit;
			if (a_keepaliveToken != 0) {
				vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask |= eyeBit;
			} else if (a_releaseToken != 0) {
				// Release is intentionally held until a non-zero cycle token.
				// Preserve a defensive pre-pose occurrence only as unknown.
				vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask &= ~eyeBit;
				vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask |= eyeBit;
			} else {
				vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask |= eyeBit;
			}
			return;
		}

		beginExactCompositorCycle();
		const uint32_t knownMask =
			vrPostLoadCompositorKeepaliveOccupiedEyeMask |
			vrPostLoadCompositorReleaseOccupiedEyeMask;
		if (a_result == vr::VRCompositorError_AlreadySubmitted) {
			// This call did not establish which texture owns the eye. Retain a
			// previously proven kind; otherwise classify it as unknown.
			if ((knownMask & eyeBit) == 0)
				vrPostLoadCompositorUnknownOccupiedEyeMask |= eyeBit;
			return;
		}

		vrPostLoadCompositorUnknownOccupiedEyeMask &= ~eyeBit;
		if (a_keepaliveToken != 0) {
			vrPostLoadCompositorKeepaliveOccupiedEyeMask |= eyeBit;
			vrPostLoadCompositorReleaseOccupiedEyeMask &= ~eyeBit;
			vrPostLoadCompositorReleaseOccupiedEpoch[eyeIndex] = 0;
		} else if (a_releaseToken != 0) {
			vrPostLoadCompositorReleaseOccupiedEyeMask |= eyeBit;
			vrPostLoadCompositorKeepaliveOccupiedEyeMask &= ~eyeBit;
			vrPostLoadCompositorReleaseOccupiedEpoch[eyeIndex] =
				a_releaseToken;
		} else {
			vrPostLoadCompositorUnknownOccupiedEyeMask |= eyeBit;
		}
	};

	// Record what OpenVR actually accepted before validating the logical hold
	// token. A reset/arm can race the blocking Submit call, but it cannot erase
	// compositor occupancy from this exact WaitGetPoses cycle.
	recordAcceptedOccupancy();
	if (a_keepaliveToken == 0 && a_releaseToken == 0) {
		if (tokenlessSubmitWasHoldRelevant &&
			a_result != vr::VRCompositorError_None) {
			// This was a hold fallback or a call that raced a hold reset. A
			// rejection or AlreadySubmitted result does not prove that this
			// exact candidate owns the eye, so keep its peer out of the same
			// compositor cycle.
			quarantineCycle();
		}
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	if (a_keepaliveToken != 0) {
		if (vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire) !=
			a_keepaliveToken) {
			if (resultNeedsCycleQuarantine()) {
				quarantineCycle();
			}
			return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
		}

		switch (a_result) {
		case vr::VRCompositorError_None:
			return VRPostLoadCompositorKeepaliveDisposition::Accepted;
		case vr::VRCompositorError_AlreadySubmitted:
			{
				const bool thisEyeAlreadyOwnsBlack =
					a_compositorCycleToken == 0 ?
						(vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask &
							eyeBit) != 0 :
						(vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
								a_compositorCycleToken &&
							(vrPostLoadCompositorKeepaliveOccupiedEyeMask &
								eyeBit) != 0);
				if (!thisEyeAlreadyOwnsBlack) {
					// AlreadySubmitted proves occupancy, not texture identity.
					// If this hook did not previously establish black for the
					// same eye, never report the keepalive as satisfied.
					quarantineCycle();
					return VRPostLoadCompositorKeepaliveDisposition::
						RejectedPeerSatisfied;
				}
			}
			return VRPostLoadCompositorKeepaliveDisposition::AlreadySatisfied;
		case vr::VRCompositorError_DoNotHaveFocus:
			// Preserve the hold across transient compositor state. A later frame
			// can retry without exposing the transition candidate. Do not let
			// the peer establish different ownership in this same cycle.
			quarantineCycle();
			return VRPostLoadCompositorKeepaliveDisposition::Retry;
		case vr::VRCompositorError_RequestFailed:
			// This generic rejection does not prove that OpenVR left the eye
			// unoccupied. Abort without issuing a visually different second
			// Submit, and quarantine peer calls until WaitGetPoses advances.
			quarantineCycle();
			FinishVRInitialLoadPresentationProtectionLocked(true);
			return VRPostLoadCompositorKeepaliveDisposition::Aborted;
		case vr::VRCompositorError_InvalidTexture:
		case vr::VRCompositorError_TextureIsOnWrongDevice:
		case vr::VRCompositorError_TextureUsesUnsupportedFormat:
		case vr::VRCompositorError_SharedTexturesNotSupported:
		case vr::VRCompositorError_InvalidBounds:
			{
				const uint32_t peerEyeBit = 1u << (eyeIndex ^ 1u);
				const bool peerOccupied =
					a_compositorCycleToken == 0 ?
						((
							 vrPostLoadCompositorPrePoseKeepaliveOccupiedEyeMask |
							 vrPostLoadCompositorPrePoseUnknownOccupiedEyeMask) &
							peerEyeBit) != 0 :
						(
							vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
								a_compositorCycleToken &&
							((vrPostLoadCompositorKeepaliveOccupiedEyeMask |
								 vrPostLoadCompositorReleaseOccupiedEyeMask |
								 vrPostLoadCompositorUnknownOccupiedEyeMask) &
								peerEyeBit) != 0);
				if (peerOccupied) {
					// A peer eye is already occupied (by this keepalive or an
					// unknown prior submit). Do not pair it with a visually
					// different candidate in this call. Abort the hold so the
					// next compositor cycle fails open instead of repeating a
					// black/stale pair until timeout.
					quarantineCycle();
					FinishVRInitialLoadPresentationProtectionLocked(true);
					return VRPostLoadCompositorKeepaliveDisposition::
						RejectedPeerSatisfied;
				}

				FinishVRInitialLoadPresentationProtectionLocked();
				return VRPostLoadCompositorKeepaliveDisposition::
					RejectedCanFallback;
			}
		case vr::VRCompositorError_IncompatibleVersion:
		case vr::VRCompositorError_IsNotSceneApplication:
		case vr::VRCompositorError_IndexOutOfRange:
		default:
			quarantineCycle();
			FinishVRInitialLoadPresentationProtectionLocked(true);
			return VRPostLoadCompositorKeepaliveDisposition::Aborted;
		}
	}

	if (vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire) !=
		a_releaseToken) {
		if (resultNeedsCycleQuarantine()) {
			quarantineCycle();
		}
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}
	if (static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(std::memory_order_acquire)) !=
		VRPostLoadCompositorHoldState::ReleaseScheduled) {
		if (resultNeedsCycleQuarantine()) {
			quarantineCycle();
		}
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	const auto* state = globals::state;
	if (!state) {
		const bool quarantine = resultNeedsCycleQuarantine();
		if (quarantine)
			quarantineCycle();
		FinishVRInitialLoadPresentationProtectionLocked(quarantine);
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const uint32_t attemptMask =
		ReadFrameEyeMaskState(
			vrPostLoadCompositorHoldReleaseAttemptEyeMaskState,
			currentFrame);
	if ((attemptMask & eyeBit) == 0) {
		if (resultNeedsCycleQuarantine()) {
			quarantineCycle();
		}
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	if (a_result == vr::VRCompositorError_AlreadySubmitted) {
		const bool thisEpochCandidateAlreadyOwnsEye =
			a_compositorCycleToken != 0 &&
			vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
				a_compositorCycleToken &&
			(vrPostLoadCompositorReleaseOccupiedEyeMask & eyeBit) != 0 &&
			vrPostLoadCompositorReleaseOccupiedEpoch[eyeIndex] ==
				a_releaseToken;
		if (!thisEpochCandidateAlreadyOwnsEye)
			quarantineCycle();
		// AlreadySubmitted did not deliver this call's proven candidate. Keep
		// the release scheduled and retry after WaitGetPoses advances.
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}
	if (a_result != vr::VRCompositorError_None) {
		quarantineCycle();
		FinishVRInitialLoadPresentationProtectionLocked(true);
		return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
	}

	const uint32_t releasedMask =
		RecordFrameEyeMaskState(
			vrPostLoadCompositorHoldReleasedEyeMaskState,
			currentFrame,
			eyeIndex);
	const bool exactStereoRelease =
		a_compositorCycleToken != 0 &&
		vrPostLoadCompositorKeepaliveOccupiedCycleToken ==
			a_compositorCycleToken &&
		(vrPostLoadCompositorReleaseOccupiedEyeMask & 0x3u) == 0x3u &&
		vrPostLoadCompositorReleaseOccupiedEpoch[0] == a_releaseToken &&
		vrPostLoadCompositorReleaseOccupiedEpoch[1] == a_releaseToken;
	if (releasedMask == 0x3u && exactStereoRelease) {
		// The exact pair proves that the current published generation is coherent.
		// Match the retained serialization owner captured at scheduling; a newer
		// creator publishes a physical marker and/or successor serialization epoch.
		const uint64_t releaseMutationEpoch =
			vrPostLoadCompositorHoldReleaseMutationEpoch.load(
				std::memory_order_acquire);
		{
			// Hold -> physical is the global ordering for presentation retirement.
			// Keep the mutation clear, hold retirement, and fade release atomic with
			// respect to a newer creator publishing its mutation boundary.
			const std::scoped_lock mutationLock(
				vrRenderScalePhysicalMutationMutex);
			const uint64_t currentMutationEpoch =
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire);
			const uint64_t currentSerializationEpoch =
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_acquire);
			if (currentMutationEpoch != 0 ||
				currentSerializationEpoch != releaseMutationEpoch) {
				quarantineCycle();
				vrPostLoadCompositorHoldReleaseFrame.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldReleaseAttemptEyeMaskState.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldReleasedEyeMaskState.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldCandidateEyeMaskState.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldCandidateStableFrame.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldCandidateStableFrameCount.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldReleaseMutationEpoch.store(0, std::memory_order_release);
				vrPostLoadCompositorHoldState.store(
					static_cast<uint32_t>(VRPostLoadCompositorHoldState::Holding),
					std::memory_order_release);
				return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
			}
			// Only an accepted startup pair can keep using its masks through the remaining load grace.
			if (IsVRStartupRenderScaleRequest(releaseMutationEpoch)) {
				vrReleasedStartupMask = {
					releaseMutationEpoch,
					vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed),
					vrPostLoadCompositorHoldReleaseGeneration.load(std::memory_order_relaxed)
				};
			}
			const uint32_t currentScopeContribution =
				a_initialLoadProtectionEpochAtSubmitEntry != 0 ? 1u : 0u;
			if (vrPostLoadCompositorInFlightSubmitCount == currentScopeContribution) {
				// Both proven eyes now own this compositor cycle. Retire the hold here
				// without publishing a quarantine so the next Submit cannot capture the
				// completed release epoch and misclassify its ordinary stereo cycle as
				// stale. Partial, mixed, and failed cycles retain their quarantine paths.
				FinishVRInitialLoadPresentationProtectionPhysicalLocked(true);
			} else {
				// BeginSubmitScope precedes the hook's serialization lock. Preserve the
				// existing terminal drain if another call already captured this epoch;
				// retiring underneath that queued scope would turn its result stale.
				vrPostLoadCompositorHoldReleaseFrame.store(
					currentFrame,
					std::memory_order_release);
				vrPostLoadCompositorHoldState.store(
					static_cast<uint32_t>(VRPostLoadCompositorHoldState::Completed),
					std::memory_order_release);
			}
			// The released pair is still the fully black frame at which Skyrim's
			// FaderMenu was paused. Resume its clock only after OpenVR has accepted
			// both eyes, so the following game frame begins the native fade-in at t=0.
			ReleaseVRLoadingFadeInHoldLocked("coherent destination stereo release");
		}
	}
	return VRPostLoadCompositorKeepaliveDisposition::NotApplicable;
}

Upscaling::VRRenderScaleOriginalSubmitDecision
Upscaling::ClassifyVRRenderScaleOriginalSubmitFallback(
	vr::EVREye a_eye,
	const vr::Texture_t* a_texture,
	const vr::VRTextureBounds_t* a_bounds) const
{
	VRRenderScaleOriginalSubmitDecision decision{};
	const auto suppress = [&]() {
		decision.disposition =
			VRRenderScaleOriginalSubmitDisposition::Suppress;
		return decision;
	};
	if (!globals::game::isVR)
		return decision;

	const uint64_t nativeRestoreGuardEpoch =
		GetVRNativeRestorePresentationGuardActiveEpoch();
	if (!a_texture ||
		!a_texture->handle ||
		a_texture->eType != vr::TextureType_DirectX) {
		if (nativeRestoreGuardEpoch != 0) {
			decision.nativeRestoreGuardEpoch =
				nativeRestoreGuardEpoch;
			decision.disposition =
				VRRenderScaleOriginalSubmitDisposition::
					NativeRestoreInvalid;
		}
		return decision;
	}

	const auto transition = GetVRRenderScaleTransitionSnapshot();
	if (nativeRestoreGuardEpoch != 0) {
		decision.nativeRestoreGuardEpoch =
			nativeRestoreGuardEpoch;
		decision.disposition =
			VRRenderScaleOriginalSubmitDisposition::
				NativeRestoreInvalid;
		if (a_eye != vr::Eye_Left && a_eye != vr::Eye_Right)
			return decision;

		const auto* state = globals::state;
		const auto& applied = transition.applied;
		const uint32_t nativeEyeWidth =
			applied.valid && !applied.active &&
					applied.transitionEpoch == transition.targetEpoch ?
				applied.displayEyeWidth :
				perfMode.trueHMDEyeWidth;
		const uint32_t nativeEyeHeight =
			applied.valid && !applied.active &&
					applied.transitionEpoch == transition.targetEpoch ?
				applied.displayEyeHeight :
				perfMode.trueHMDEyeHeight;
		const UpscaleMethod targetMethod =
			applied.valid && !applied.active &&
					applied.transitionEpoch == transition.targetEpoch ?
				applied.method :
				GetConfiguredUpscaleMethodForTransition();
		const uint32_t currentFrame =
			state ? std::max(state->frameCount, 1u) : 0u;
		if (!state ||
			nativeEyeWidth == 0 ||
			nativeEyeHeight == 0 ||
			transition.stateFrame == 0 ||
			currentFrame <= transition.stateFrame ||
			IsSubmitStageDeviceLost() ||
			pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
			postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
			HasPendingVRUpscalingTransition() ||
			(IsVendorUpscalingMethod(targetMethod) &&
				HasPendingVRVendorRuntimeReset(*this, targetMethod))) {
			return decision;
		}

		const std::shared_lock recreateReadLock(
			Hooks::GetRenderTargetRecreationMutex());
		if (pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire)) {
			return decision;
		}
		auto* sourceTexture =
			static_cast<ID3D11Texture2D*>(a_texture->handle);
		D3D11_TEXTURE2D_DESC sourceDesc{};
		sourceTexture->GetDesc(&sourceDesc);
		const uint32_t eyeIndex = a_eye == vr::Eye_Right ? 1u : 0u;
		const float2 nativeSize{
			static_cast<float>(nativeEyeWidth * 2u),
			static_cast<float>(nativeEyeHeight)
		};
		const bool knownNativeOutput =
			IsVRNativeEngineOutputSubmitTexture(sourceTexture) ||
			(IsVendorUpscalingMethod(targetMethod) &&
				IsVRFixedVendorOutputSubmitTexture(*this, sourceTexture));
		const bool currentFrameVendorOutputComplete =
			!IsVendorUpscalingMethod(targetMethod) ||
			vrMainPassVendorDispatchCompletedFrame.load(
				std::memory_order_acquire) == currentFrame;
		const bool exactNativeOriginal =
			IsVRRenderScalePhysicalTargetProfilePublishableLocked(
				state,
				nativeSize,
				nativeSize) &&
			sourceDesc.ArraySize == 1 &&
			sourceDesc.MipLevels == 1 &&
			sourceDesc.SampleDesc.Count == 1 &&
			sourceDesc.Width == nativeEyeWidth * 2u &&
			sourceDesc.Height == nativeEyeHeight &&
			knownNativeOutput &&
			currentFrameVendorOutputComplete &&
			InputBoundsMatchCombinedStereoEye(a_bounds, eyeIndex);
		if (exactNativeOriginal) {
			decision.disposition =
				VRRenderScaleOriginalSubmitDisposition::
					NativeRestoreContinuity;
		}
		return decision;
	}
	if (IsVRProtectedFullSizeSubmitTexture(a_texture))
		return decision;

	const auto* state = globals::state;
	if (!IsVRRenderScaleModeLatched())
		return decision;

	if (!state)
		return decision;

	const bool currentMenuTransaction =
		vrMenuFrameTransaction.frame == state->frameCount;
	// Once composition has failed, suppressing Skyrim's original eye texture
	// would leave OpenVR with no replacement at all. Fail open to that valid
	// texture; one reduced/incomplete menu frame is preferable to dropping the
	// headset into the compositor waiting room.
	if (currentMenuTransaction && vrMenuFrameTransaction.poisoned)
		return decision;
	const bool originalMissingOwnedMenuWork =
		currentMenuTransaction &&
		vrMenuFrameTransaction.OwnsPresentationWork();
	if (originalMissingOwnedMenuWork)
		return suppress();
	// With no owned UI work, Loading's original framebuffer retains Skyrim's fade.
	if (IsVRLoadingPresentationContextActive(state)) {
		return decision;
	}
	// Stored menu pixels cannot invalidate an untouched original submission.
	if (!IsVRLoadingSubmitProtectionContextActive(*this, state)) {
		return decision;
	}

	float2 finalOutputSize = perfMode.GetDisplayScreenSize();
	if (finalOutputSize.x <= 0.0f || finalOutputSize.y <= 0.0f)
		finalOutputSize = runtimeResolutionPlan.finalOutputSize;

	const uint32_t finalWidth =
		ClampPositiveDimension(finalOutputSize.x);
	const uint32_t finalHeight =
		ClampPositiveDimension(finalOutputSize.y);
	if (!finalWidth || !finalHeight)
		return decision;

	auto* sourceTexture =
		static_cast<ID3D11Texture2D*>(a_texture->handle);
	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);
	if (sourceDesc.SampleDesc.Count != 1)
		return decision;

	const uint32_t requiredWidth =
		sourceDesc.ArraySize > 1 ?
			std::max<uint32_t>(1u, finalWidth / 2u) :
			finalWidth;
	const uint32_t requiredHeight = finalHeight;
	return sourceDesc.Width < requiredWidth ||
	               sourceDesc.Height < requiredHeight ?
	           suppress() :
	           decision;
}
