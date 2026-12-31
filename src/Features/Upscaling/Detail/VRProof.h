#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "State.h"
#include <cstdint>

namespace UpscalingDetail
{
	bool IsVRRenderScaleResolutionPlanExact(
		const Upscaling::RuntimeResolutionPlan& a_plan,
		const Upscaling::PerfModeState::BootSnapshot& a_boot);

	template <class Transition>
	bool IsVRRenderScalePhysicalVendorContractExact(
		const Transition& a_transition,
		const Upscaling::PerfModeState::BootSnapshot& a_boot,
		Upscaling::UpscaleMethod a_runtimeMethod)
	{
		const auto& applied = a_transition.applied;
		return IsVendorUpscalingMethod(a_runtimeMethod) &&
		       (a_transition.state == Upscaling::VRRenderScaleTransitionState::Stabilizing ||
				   a_transition.state == Upscaling::VRRenderScaleTransitionState::Active) &&
		       a_boot.valid &&
		       a_boot.active &&
		       a_boot.renderScaleEnabled &&
		       a_boot.perfModeEnabled &&
		       a_boot.generation != 0 &&
		       a_boot.method == a_runtimeMethod &&
		       applied.valid &&
		       applied.active &&
		       applied.transitionEpoch != 0 &&
		       a_transition.targetEpoch == applied.transitionEpoch &&
		       applied.contractGeneration == a_boot.generation &&
		       applied.method == a_runtimeMethod &&
		       ClampQualityModeUInt(applied.qualityMode) ==
		           ClampQualityModeUInt(a_boot.qualityMode) &&
		       (a_runtimeMethod != Upscaling::UpscaleMethod::kDLSS ||
				   Upscaling::ClampDLSSPresetUInt(applied.dlssPreset) ==
					   Upscaling::ClampDLSSPresetUInt(a_boot.dlssPreset)) &&
		       applied.renderScaleModeEnabled &&
		       applied.perfModeEnabled &&
		       applied.renderEyeWidth == a_boot.renderEyeWidth &&
		       applied.renderEyeHeight == a_boot.renderEyeHeight &&
		       applied.displayEyeWidth == a_boot.displayEyeWidth &&
		       applied.displayEyeHeight == a_boot.displayEyeHeight;
	}

	template <class Transition>
	bool IsVRRenderScaleAppliedVendorContractExact(
		const Transition& a_transition,
		const Upscaling::PerfModeState::BootSnapshot& a_boot,
		Upscaling::UpscaleMethod a_runtimeMethod)
	{
		return a_boot.submitStageVendorAllowed &&
		       IsVRRenderScalePhysicalVendorContractExact(
				   a_transition,
				   a_boot,
				   a_runtimeMethod);
	}

	struct VRSubmitStageMaskRepairProof
	{
		Upscaling::VRRenderScaleTransitionState transitionState =
			Upscaling::VRRenderScaleTransitionState::Idle;
		Upscaling::UpscaleMethod method = Upscaling::UpscaleMethod::kNONE;
		uint32_t generation = 0;
		std::uintptr_t colorIdentity = 0;
		bool mayBypassMaskDeferral = false;
	};

	enum class VRSubmitMaskSurface : uint8_t
	{
		Input,
		Output
	};

	std::optional<VRSubmitStageMaskRepairProof> ValidateVRSubmitStageMaskRepairContract(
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
		VRSubmitMaskSurface a_surface = VRSubmitMaskSurface::Output);

	bool IsVRFixedVendorResolutionPlanOwnerExact(
		const Upscaling::RuntimeResolutionPlan& a_plan,
		Upscaling::UpscaleMethod a_runtimeMethod);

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
		bool a_saveLoadException);
}
