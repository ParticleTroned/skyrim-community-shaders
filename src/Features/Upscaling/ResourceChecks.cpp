#include "Features/Upscaling.h"
#include "Features/Upscaling/CompositeOutputFormat.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/FSRColorContractDevBenchBridge.h"
#include "Features/Upscaling/FSRHostLifecyclePolicy.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/FullscreenPassState.h"
#include "Utils/Game.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	uint64_t BuildUpscalingResourceMutationSettingsKey(const Upscaling::Settings& a_settings)
	{
		uint64_t hash = 0xCBF29CE484222325ull;
		auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};
		auto addFloat = [&](float a_value) {
			add(QuantizeResourceCheckFloat(a_value));
		};

		add(std::min<uint>(a_settings.upscaleMethod, static_cast<uint>(Upscaling::UpscaleMethod::kDLSS)));
		add(std::min<uint>(a_settings.upscaleMethodNoDLSS, static_cast<uint>(Upscaling::UpscaleMethod::kFSR)));
		add(ClampQualityModeUInt(a_settings.qualityMode));
		add(Upscaling::ClampDLSSPresetUInt(a_settings.dlssPreset));
		add(ClampToggleUInt(a_settings.renderScaleMode));
		add(ClampToggleUInt(a_settings.perfMode));
		add(ClampToggleUInt(a_settings.frameGenerationMode));
		add(a_settings.fsr4RuntimeEnable);
		const bool foveatedRequested = a_settings.foveatedVendorDispatch;
		add(foveatedRequested);
		if (!foveatedRequested)
			return hash;

		add(a_settings.foveatedPeripheryMaskVisualization);
		add(a_settings.foveatedDisableOuterFeather);
		const bool peripheryTAARequested = a_settings.periphery_taa_enable;
		add(peripheryTAARequested);
		add(a_settings.neuralRenderingEnabled);
		if (a_settings.neuralRenderingEnabled) {
			add(static_cast<uint64_t>(NeuralRendering::ResolveInsertionPoint(
				NeuralRendering::ClampRenderingMode(a_settings.neuralRenderingMode))));
		}
		if (UsesFinalLdrNeuralBlend(a_settings)) {
			addFloat(ClampFoveatedBlendFeather(
				a_settings.neuralRenderingBlendFeather));
		}
		addFloat(ClampFoveatedCenterHorizontalScale(a_settings.foveatedCenterHorizontalScale));
		addFloat(ClampFoveatedMaskOffsetAdjustment(a_settings.foveatedLeftEyeMaskOffsetX));
		addFloat(ClampFoveatedMaskOffsetAdjustment(a_settings.foveatedLeftEyeMaskOffsetY));
		addFloat(ClampFoveatedMaskOffsetAdjustment(a_settings.foveatedRightEyeMaskOffsetX));
		addFloat(ClampFoveatedMaskOffsetAdjustment(a_settings.foveatedRightEyeMaskOffsetY));
		if (peripheryTAARequested) {
			add(FoveatedMaskCalibration::UsesIndependentLegacyTaaProfile(a_settings));
			addFloat(ClampFoveatedCenterScale(a_settings.foveatedCenterArea));
			const float centerArea = ClampFoveatedCenterScale(
				a_settings.periphery_taa_center_area);
			addFloat(centerArea);
			addFloat(ClampPeripheryTAAOuterScaleForCenter(
				a_settings.periphery_taa_outer_scale,
				centerArea));
			if (!a_settings.foveatedPeripheryMaskVisualization) {
				addFloat(ClampPeripheryTAACenterBlendFeather(
					a_settings.periphery_taa_center_blend_feather));
			}
		} else {
			addFloat(ClampFoveatedCenterScale(a_settings.foveatedCenterArea));
			addFloat(ClampFoveatedBlendFeather(a_settings.foveatedOuterBlendFeather));
		}
		return hash;
	}

	uint64_t BuildResourceCheckStableKey(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		const auto& settings = a_upscaling.settings;
		uint64_t hash = 0xCBF29CE484222325ull;
		auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};
		auto addFloat = [&](float a_value) {
			add(QuantizeResourceCheckFloat(a_value));
		};

		add(static_cast<uint64_t>(a_upscaleMethod));
		add(a_upscaling.GetRuntimeQualityMode());
		if (a_upscaleMethod == Upscaling::UpscaleMethod::kDLSS)
			add(a_upscaling.GetRuntimeDLSSPreset());

		const uint32_t trackedRenderScaleMode = !globals::game::isVR ?
		                                            (a_upscaling.IsRenderScaleModeRequested() ? 1u : 0u) :
		                                            (IsRenderScaleMethodEligible(a_upscaleMethod) && a_upscaling.IsVRRenderScaleModeLatched() ? 1u : 0u);
		add(trackedRenderScaleMode);
		add(globals::game::isVR ? trackedRenderScaleMode : ClampToggleUInt(settings.perfMode));
		if (globals::game::isVR)
			add(a_upscaling.GetVRVendorEffectiveWorkGateState());
		add(settings.frameGenerationMode && a_upscaling.d3d12SwapChainActive);
		if (a_upscaleMethod == Upscaling::UpscaleMethod::kFSR) {
			const bool runtimePathActive = a_upscaling.IsFSRRuntimePathActive(a_upscaleMethod);
			const bool runtimeFsr4Configured =
				a_upscaling.GetRuntimeFSR4Enabled() &&
				Upscaling::fidelityFX.IsRuntimeFsr4Available();
			const bool runtimeFsr4PathActive = a_upscaling.IsFSRRuntimeFsr4PathActive(a_upscaleMethod);

			add(runtimePathActive);
			add(runtimeFsr4Configured);
			add(runtimeFsr4PathActive);
		}

		const bool foveatedDispatchActive = a_upscaling.IsFoveatedVendorDispatchEnabled(a_upscaleMethod);
		add(foveatedDispatchActive);
		if (foveatedDispatchActive) {
			const bool peripheryTAAEnabled = a_upscaling.IsPeripheryTAAEnabled(a_upscaleMethod);
			const bool peripheryTAAPathActive =
				a_upscaling.IsPeripheryTAAPathActive(a_upscaleMethod);
			add(peripheryTAAEnabled);
			add(peripheryTAAPathActive);
			add(settings.foveatedDisableOuterFeather);
			addFloat(GetNormalFoveatedBlendFeather(
				settings,
				peripheryTAAPathActive));
			if (a_upscaleMethod == Upscaling::UpscaleMethod::kDLSS &&
				UsesFinalLdrNeuralBlend(settings)) {
				addFloat(ClampFoveatedBlendFeather(
					settings.neuralRenderingBlendFeather));
			}
			addFloat(ClampFoveatedCenterHorizontalScale(settings.foveatedCenterHorizontalScale));
			addFloat(ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetX));
			addFloat(ClampFoveatedMaskOffsetAdjustment(settings.foveatedLeftEyeMaskOffsetY));
			addFloat(ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetX));
			addFloat(ClampFoveatedMaskOffsetAdjustment(settings.foveatedRightEyeMaskOffsetY));
			if (peripheryTAAEnabled) {
				const float clampedPeripheryTAACenterArea = ClampFoveatedCenterScale(settings.periphery_taa_center_area);
				addFloat(clampedPeripheryTAACenterArea);
				addFloat(ClampPeripheryTAAOuterScaleForCenter(settings.periphery_taa_outer_scale, clampedPeripheryTAACenterArea));
			} else {
				addFloat(ClampFoveatedCenterScale(settings.foveatedCenterArea));
			}
		}
		return hash;
	}

	uint64_t BuildCommonResourceRecoveryRequestKey(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_upscaleMethod)
	{
		uint64_t hash = BuildResourceCheckStableKey(a_upscaling, a_upscaleMethod);
		const auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};

		add(a_upscaling.GetVRVendorEvaluationContractGeneration(
			a_upscaleMethod));
		add(a_upscaling.GetVRRenderScaleTransitionSnapshot().targetEpoch);
		add(a_upscaling.pendingDLSSResetGeneration.load(std::memory_order_acquire));
		add(a_upscaling.pendingFSRResetGeneration.load(std::memory_order_acquire));
		add(a_upscaling.pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire));
		add(a_upscaling.IsSubmitStageDeviceLost());
		return hash;
	}

	uint64_t BuildFSRResourceLifecycleRequestKey(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_upscaleMethod)
	{
		uint64_t hash = BuildUpscalingResourceMutationSettingsKey(a_upscaling.settings);
		const auto add = [&](uint64_t a_value) {
			hash = HashResourceCheckValue(hash, a_value);
		};
		const auto addFloat = [&](float a_value) {
			add(QuantizeResourceCheckFloat(a_value));
		};

		add(static_cast<uint64_t>(a_upscaleMethod));
		const auto& plan = a_upscaling.GetRuntimeResolutionPlan();
		addFloat(plan.engineRenderSize.x);
		addFloat(plan.engineRenderSize.y);
		addFloat(plan.finalOutputSize.x);
		addFloat(plan.finalOutputSize.y);
		add(a_upscaling.GetVRVendorEvaluationContractGeneration(
			a_upscaleMethod));
		add(a_upscaling.GetVRRenderScaleTransitionSnapshot().targetEpoch);
		return hash;
	}

	bool IsSameTerminalFSRResourceRequest(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller)
	{
		const auto& lifecycle = a_controller.fsrLifecycle;
		if (lifecycle.phase != Upscaling::VRVendorRuntimeLifecyclePhase::Failed)
			return false;

		const bool sameTransitionEpoch =
			lifecycle.transitionEpoch != 0 &&
			lifecycle.transitionEpoch == a_controller.targetEpoch;
		const bool failedFSRNativeRecoveryPending =
			a_controller.stable.valid &&
			a_controller.stable.method == Upscaling::UpscaleMethod::kFSR &&
			lifecycle.requestedGeneration != 0 &&
			a_controller.stable.contractGeneration == lifecycle.requestedGeneration &&
			a_controller.requested.valid &&
			a_controller.requested.origin == Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch &&
			a_controller.requested.method == Upscaling::UpscaleMethod::kTAA &&
			!a_controller.requested.active;
		return sameTransitionEpoch || failedFSRNativeRecoveryPending;
	}

	bool IsSameTerminalFSRResourceRequest(const Upscaling& a_upscaling, uint64_t a_requestKey)
	{
		return (a_upscaling.fsrResourceFailureRequestKey &&
				   *a_upscaling.fsrResourceFailureRequestKey == a_requestKey) ||
		       IsSameTerminalFSRResourceRequest(a_upscaling.GetVRRenderScaleTransitionSnapshot());
	}

	bool IsSameTerminalFSRResourceRequest(const Upscaling& a_upscaling)
	{
		return IsSameTerminalFSRResourceRequest(a_upscaling,
			BuildFSRResourceLifecycleRequestKey(a_upscaling, Upscaling::UpscaleMethod::kFSR));
	}

	bool ShouldRetainInactiveFSROwnership(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_targetMethod,
		std::optional<bool> a_sameTerminalRequest)
	{
		return FSRHostLifecyclePolicy::CanRetainQuarantinedHostOwnership(
				   a_upscaling.fidelityFX.IsHostFSRStateQuarantined(),
				   a_targetMethod == Upscaling::UpscaleMethod::kFSR) ||
		       (a_targetMethod != Upscaling::UpscaleMethod::kFSR &&
				   (a_sameTerminalRequest ? *a_sameTerminalRequest : IsSameTerminalFSRResourceRequest(a_upscaling)));
	}
}

bool Upscaling::CheckResources(UpscaleMethod a_upscalemethod)
{
	if (ShouldDeferVRVendorLifecycleMutation()) {
		resourceCheckLastCompletedFrame = std::numeric_limits<uint32_t>::max();
		resourceCheckLastCompletedMethod = UpscaleMethod::kNONE;
		resourceCheckLastCompletedGateState = GetVRVendorEffectiveWorkGateState();
		resourceCheckStable = false;
		resourceCheckStableMethod = UpscaleMethod::kNONE;
		resourceCheckStableKey = 0;
		return false;
	}

	resourceCheckLastCompletedFrame = std::numeric_limits<uint32_t>::max();
	resourceCheckLastCompletedMethod = UpscaleMethod::kNONE;
	resourceCheckStable = false;
	resourceCheckStableMethod = UpscaleMethod::kNONE;
	resourceCheckStableKey = 0;
	const uint64_t fsrResourceRequestKey =
		BuildFSRResourceLifecycleRequestKey(*this, UpscaleMethod::kFSR);
	if (fsrResourceFailureRequestKey &&
		*fsrResourceFailureRequestKey != fsrResourceRequestKey) {
		fsrResourceFailureRequestKey.reset();
	}
	const bool sameTerminalFSRRequest =
		IsSameTerminalFSRResourceRequest(*this);
	if (a_upscalemethod == UpscaleMethod::kFSR && sameTerminalFSRRequest)
		return false;
	const bool retainTerminalInactiveFSRResources =
		ShouldRetainInactiveFSROwnership(*this, a_upscalemethod);
	const auto acceptFSRResourceLifecycleResult =
		[&](FidelityFX::LifecycleResult a_result, const char* a_reason) {
			if (a_result == FidelityFX::LifecycleResult::Ready)
				return true;

			HandleFSRLifecycleDeviceLoss(a_result, a_reason);

			const uint32_t generation =
				GetVRVendorEvaluationContractGeneration(UpscaleMethod::kFSR);
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, generation);
			RecordVRVendorRuntimeLifecycle(
				UpscaleMethod::kFSR,
				a_result == FidelityFX::LifecycleResult::Pending ?
					VRVendorRuntimeLifecyclePhase::WaitingForDrain :
					VRVendorRuntimeLifecyclePhase::Failed,
				generation,
				a_reason);
			if (a_result == FidelityFX::LifecycleResult::Failed)
				fsrResourceFailureRequestKey = fsrResourceRequestKey;
			return false;
		};

	struct FoveatedLayoutKey
	{
		int32_t centerScaleQ = 0;
		int32_t centerHorizontalScaleQ = 0;
		int32_t centerFeatherQ = 0;
		std::array<int32_t, 4> centerOffsetQ{};
	};

	const auto makeFoveatedLayoutKey = [&](bool usePeripheryTAAProfile, bool usePeripheryTAAPath) {
		const auto profile = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
		const float normalCenterFeather = GetNormalFoveatedBlendFeather(
			settings, usePeripheryTAAPath);
		const float centerFeather = GetFoveatedReconstructionSupportFeather(
			settings,
			normalCenterFeather,
			a_upscalemethod == UpscaleMethod::kDLSS);
		const auto centerOffsets = GetResolvedFoveatedMaskCenterOffsets(usePeripheryTAAProfile);

		FoveatedLayoutKey key{};
		key.centerScaleQ = QuantizePeripheryTAATileParam(profile.centerScale);
		key.centerHorizontalScaleQ = QuantizePeripheryTAATileParam(profile.centerHorizontalScale);
		key.centerFeatherQ = QuantizePeripheryTAATileParam(centerFeather);
		key.centerOffsetQ = {
			QuantizePeripheryTAATileParam(centerOffsets[0].x),
			QuantizePeripheryTAATileParam(centerOffsets[0].y),
			QuantizePeripheryTAATileParam(centerOffsets[1].x),
			QuantizePeripheryTAATileParam(centerOffsets[1].y)
		};
		return key;
	};
	const auto getTrackedRenderScaleMode = [&]() {
		if (!globals::game::isVR)
			return IsRenderScaleModeRequested() ? 1u : 0u;

		if (!IsRenderScaleMethodEligible(a_upscalemethod))
			return 0u;

		return IsVRRenderScaleModeLatched() ? 1u : 0u;
	};
	const auto getTrackedPerfMode = [&]() {
		if (!globals::game::isVR)
			return ClampToggleUInt(settings.perfMode);

		return IsVRRenderScaleModeLatched() ? 1u : 0u;
	};

	static auto previousUpscaleMode = UpscaleMethod::kTAA;
	static bool previousFrameGenMode = false;
	static bool previousFoveatedDispatch = false;
	static bool previousPeripheryTAA = false;
	static bool previousFSRRuntimePathActive = false;
	static bool previousFSRRuntimeFsr4Configured = false;
	static bool previousFSRRuntimeFsr4Active = false;
	static uint32_t previousQualityMode = GetRuntimeQualityMode();
	static uint32_t previousDLSSPreset = GetRuntimeDLSSPreset();
	static uint32_t previousRenderScaleMode = getTrackedRenderScaleMode();
	static uint32_t previousPerfMode = getTrackedPerfMode();
	static FoveatedLayoutKey previousFoveatedLayout = makeFoveatedLayoutKey(settings.periphery_taa_enable, settings.periphery_taa_enable);

	bool frameGenModeCurrent = (settings.frameGenerationMode && d3d12SwapChainActive);
	bool frameGenModeChanged = frameGenModeCurrent != previousFrameGenMode;
	bool upscaleModeChanged = (previousUpscaleMode != a_upscalemethod);
	const uint32_t qualityModeCurrent = GetRuntimeQualityMode();
	const uint32_t dlssPresetCurrent = GetRuntimeDLSSPreset();
	const uint32_t renderScaleModeCurrent = getTrackedRenderScaleMode();
	const uint32_t perfModeCurrent = getTrackedPerfMode();
	const bool qualityModeChanged = previousQualityMode != qualityModeCurrent;
	const bool dlssPresetChanged = previousDLSSPreset != dlssPresetCurrent;
	const bool renderScaleModeChanged = previousRenderScaleMode != renderScaleModeCurrent;
	const bool perfModeChanged = previousPerfMode != perfModeCurrent;
	const bool dlssQualityModeChanged = qualityModeChanged && (previousUpscaleMode == UpscaleMethod::kDLSS || a_upscalemethod == UpscaleMethod::kDLSS);
	const bool dlssPresetResourceChanged = dlssPresetChanged && (previousUpscaleMode == UpscaleMethod::kDLSS || a_upscalemethod == UpscaleMethod::kDLSS);
	const bool dlssResourceSettingsChanged = dlssQualityModeChanged || dlssPresetResourceChanged;
	const bool dlssOptionSettingsChanged =
		dlssResourceSettingsChanged &&
		previousUpscaleMode == UpscaleMethod::kDLSS &&
		a_upscalemethod == UpscaleMethod::kDLSS;
	const bool neuralFeatureUpscalingModeChanged =
		dlssQualityModeChanged &&
		previousUpscaleMode == UpscaleMethod::kDLSS &&
		a_upscalemethod == UpscaleMethod::kDLSS &&
		IsRenderScaleQualityMode(previousQualityMode) !=
			IsRenderScaleQualityMode(qualityModeCurrent);
	const bool fsrQualityModeChanged = qualityModeChanged && (previousUpscaleMode == UpscaleMethod::kFSR || a_upscalemethod == UpscaleMethod::kFSR);
	const bool foveatedDispatchCurrent = IsFoveatedVendorDispatchEnabled(a_upscalemethod);
	const bool peripheryTAACurrent = IsPeripheryTAAEnabled(a_upscalemethod);
	const bool peripheryTAAPathCurrent = IsPeripheryTAAPathActive(a_upscalemethod);
	const bool fsrRuntimePathCurrent = IsFSRRuntimePathActive(a_upscalemethod);
	const bool fsrRuntimeFsr4Configured =
		a_upscalemethod == UpscaleMethod::kFSR &&
		GetRuntimeFSR4Enabled() &&
		fidelityFX.IsRuntimeFsr4Available();
	const bool fsrRuntimeFsr4Current = IsFSRRuntimeFsr4PathActive(a_upscalemethod);
	const FoveatedLayoutKey foveatedLayoutCurrent = makeFoveatedLayoutKey(peripheryTAACurrent, peripheryTAAPathCurrent);
	const bool compareFoveatedScale = foveatedDispatchCurrent || previousFoveatedDispatch;
	const bool foveatedDispatchToggleChanged = previousFoveatedDispatch != foveatedDispatchCurrent;
	const bool foveatedGeometryChanged =
		compareFoveatedScale &&
		(previousFoveatedLayout.centerScaleQ != foveatedLayoutCurrent.centerScaleQ ||
			previousFoveatedLayout.centerHorizontalScaleQ != foveatedLayoutCurrent.centerHorizontalScaleQ ||
			previousFoveatedLayout.centerFeatherQ != foveatedLayoutCurrent.centerFeatherQ ||
			previousFoveatedLayout.centerOffsetQ != foveatedLayoutCurrent.centerOffsetQ);
	const bool foveatedDispatchChanged = foveatedDispatchToggleChanged || foveatedGeometryChanged;
	const bool peripheryTAAChanged = previousPeripheryTAA != peripheryTAACurrent;
	const bool compareFSRRuntimePath = a_upscalemethod == UpscaleMethod::kFSR || previousUpscaleMode == UpscaleMethod::kFSR;
	const bool fsrRuntimePathChanged = compareFSRRuntimePath && previousFSRRuntimePathActive != fsrRuntimePathCurrent;
	const bool fsrRuntimeFsr4ConfiguredChanged =
		compareFSRRuntimePath &&
		(fsrRuntimePathCurrent || previousFSRRuntimePathActive) &&
		previousFSRRuntimeFsr4Configured != fsrRuntimeFsr4Configured;
	const bool fsrRuntimeVersionChanged =
		compareFSRRuntimePath &&
		(fsrRuntimePathCurrent || previousFSRRuntimePathActive) &&
		previousFSRRuntimeFsr4Active != fsrRuntimeFsr4Current;
	const bool fsrRuntimeFoveatedLayoutChanged =
		a_upscalemethod == UpscaleMethod::kFSR &&
		fsrRuntimePathCurrent &&
		foveatedDispatchChanged;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool fsrColorContractReplacementReady =
		a_upscalemethod == UpscaleMethod::kFSR &&
		fidelityFX.GetDevBenchFsrColorContractReplacementState() ==
			FSRColorContractPolicy::ReplacementState::Ready;
#else
	constexpr bool fsrColorContractReplacementReady = false;
#endif
	const auto canPreserveFSRResourcesForCurrentVRPlan = [&]() {
		if (!globals::game::isVR ||
			runtimeResolutionPlan.finalOutputSize.x <= 0.0f ||
			runtimeResolutionPlan.finalOutputSize.y <= 0.0f ||
			runtimeResolutionPlan.engineRenderSize.x <= 0.0f ||
			runtimeResolutionPlan.engineRenderSize.y <= 0.0f) {
			return false;
		}

		const uint32_t displayWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.x) / 2u);
		const uint32_t displayHeight = ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.y);
		const uint32_t renderWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.x) / 2u);
		const uint32_t renderHeight = ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.y);
		return fidelityFX.AreFSRProviderContextsCompatible(
			renderWidthPerEye,
			renderHeight,
			displayWidthPerEye,
			displayHeight,
			2u,
			GetRuntimeFSR4Enabled());
	};
	const bool vrFSRQualityChangeCanPreserveResources =
		fsrQualityModeChanged &&
		previousUpscaleMode == UpscaleMethod::kFSR &&
		a_upscalemethod == UpscaleMethod::kFSR &&
		!fsrRuntimePathChanged &&
		!fsrRuntimeFsr4ConfiguredChanged &&
		!fsrRuntimeVersionChanged &&
		!pendingFSRReset.load(std::memory_order_acquire) &&
		canPreserveFSRResourcesForCurrentVRPlan();
	const bool runtimeFailureFallbackCanPreserveHostFSR =
		VRVendorRelatchPolicy::CanReuseHostFSRAfterRuntimeFailure({
			.isVR = globals::game::isVR,
			.targetIsFSR = a_upscalemethod == UpscaleMethod::kFSR,
			.runtimePathChanged = fsrRuntimePathChanged,
			.runtimeFailureLatched =
				fidelityFX.IsRuntimeUpscalerFailureLatched(),
			.fsrResetPending =
				pendingFSRReset.load(std::memory_order_acquire),
			.postLoadResetPending =
				postLoadRuntimeResetPending.load(std::memory_order_acquire),
			.primaryDeviceLost = IsSubmitStageDeviceLost(),
			.hostResourcesCompatible =
				canPreserveFSRResourcesForCurrentVRPlan(),
		});
	const bool renderScaleTransitionRelevant = ShouldIncludeInactiveVRVendorReset(*this, a_upscalemethod);
	const bool resourceChangeDetected =
		upscaleModeChanged ||
		frameGenModeChanged ||
		foveatedDispatchChanged ||
		peripheryTAAChanged ||
		fsrRuntimePathChanged ||
		fsrRuntimeFsr4ConfiguredChanged ||
		fsrRuntimeVersionChanged ||
		fsrColorContractReplacementReady ||
		qualityModeChanged ||
		dlssPresetResourceChanged ||
		renderScaleModeChanged ||
		perfModeChanged;
	const bool physicalRelatchPending =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire);
	const bool physicalRelatchInProgress =
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire);
	const bool vrRenderScaleRelatchOwnsResourceChange =
		globals::game::isVR &&
		(physicalRelatchPending || physicalRelatchInProgress);
	const auto relatchController = GetVRRenderScaleTransitionSnapshot();
	const bool appliedStatePublishable =
		relatchController.state == VRRenderScaleTransitionState::Stabilizing ||
		relatchController.state == VRRenderScaleTransitionState::Active;
	const bool vrRenderScaleRelatchCanSyncResourceChange =
		globals::game::isVR &&
		VRVendorRelatchPolicy::CanSyncRelatchResourceTracking({
			.syncPending =
				vrRenderScaleResourceTrackingSyncPending.load(
					std::memory_order_acquire),
			.physicalRelatchPending = physicalRelatchPending,
			.physicalRelatchInProgress = physicalRelatchInProgress,
			.appliedProfileValid = relatchController.applied.valid,
			.appliedOwnsCurrentTarget =
				relatchController.applied.valid &&
				relatchController.targetEpoch != 0 &&
				relatchController.applied.transitionEpoch ==
					relatchController.targetEpoch,
			.appliedStatePublishable = appliedStatePublishable,
			.frameGenerationChanged = frameGenModeChanged,
			.foveatedChanged = foveatedDispatchChanged,
			.peripheryTAAChanged = peripheryTAAChanged,
		});
	auto syncResourceChangeTracking = [&]() {
		previousUpscaleMode = a_upscalemethod;
		previousFrameGenMode = (settings.frameGenerationMode && d3d12SwapChainActive);
		previousFoveatedDispatch = foveatedDispatchCurrent;
		previousPeripheryTAA = peripheryTAACurrent;
		previousFSRRuntimePathActive = fsrRuntimePathCurrent;
		previousFSRRuntimeFsr4Configured = fsrRuntimeFsr4Configured;
		previousFSRRuntimeFsr4Active = fsrRuntimeFsr4Current;
		previousQualityMode = qualityModeCurrent;
		previousDLSSPreset = dlssPresetCurrent;
		previousRenderScaleMode = renderScaleModeCurrent;
		previousPerfMode = perfModeCurrent;
		previousFoveatedLayout = foveatedLayoutCurrent;
		previousVendorUpscalerSelected = a_upscalemethod == UpscaleMethod::kDLSS || a_upscalemethod == UpscaleMethod::kFSR;
	};

	if (resourceChangeDetected && vrRenderScaleRelatchCanSyncResourceChange) {
		syncResourceChangeTracking();
		vrDLSSSettingsRelatched.store(false, std::memory_order_release);
		vrRenderScaleResourceTrackingSyncPending.store(false, std::memory_order_release);
	} else if (resourceChangeDetected && vrRenderScaleRelatchOwnsResourceChange) {
		return false;
	} else if (resourceChangeDetected) {
		logger::debug("[Upscaling] Resource change detected - Upscale: {} ({}) -> {} ({}), Quality: {} -> {}, DLSSPreset: {} -> {}, SubmitStage: {} -> {}, VRRenderScaleLatch: {} -> {}, FrameGen: {} -> {} (d3d12Active={}), FSRRuntimePath: {} -> {}",
			static_cast<int>(previousUpscaleMode), magic_enum::enum_name(previousUpscaleMode), static_cast<int>(a_upscalemethod), magic_enum::enum_name(a_upscalemethod),
			previousQualityMode, qualityModeCurrent, previousDLSSPreset, dlssPresetCurrent, previousRenderScaleMode, renderScaleModeCurrent, previousPerfMode, perfModeCurrent, previousFrameGenMode, frameGenModeCurrent, d3d12SwapChainActive.load(std::memory_order_acquire), previousFSRRuntimePathActive, fsrRuntimePathCurrent);

		const bool requiresFullPipelineUnbind =
			upscaleModeChanged ||
			renderScaleModeChanged ||
			perfModeChanged ||
			frameGenModeChanged ||
			fsrRuntimePathChanged ||
			fsrRuntimeFsr4ConfiguredChanged ||
			(fsrRuntimeVersionChanged && !fidelityFX.IsRuntimeFsr4FailureLatched()) ||
			fsrColorContractReplacementReady ||
			dlssResourceSettingsChanged ||
			fsrQualityModeChanged;
		if (requiresFullPipelineUnbind)
			UnbindUpscalingResources();

		if (renderScaleModeChanged || perfModeChanged) {
			if (globals::game::isVR) {
				if (ResetVRSubmitStageState(false) != VRVendorResourceResetResult::Ready)
					return false;
			} else {
				RequestHistoryReset();
			}
		}

		const auto createFSRResourcesWhenSafe = [&]() {
			auto createResult = fidelityFX.CreateFSRResources();
			const bool compatibleResourcesCreated =
				createResult == FidelityFX::LifecycleResult::Ready &&
				(!globals::game::isVR ||
					a_upscalemethod != UpscaleMethod::kFSR ||
					canPreserveFSRResourcesForCurrentVRPlan());
			if (createResult == FidelityFX::LifecycleResult::Ready && !compatibleResourcesCreated)
				createResult = FidelityFX::LifecycleResult::Failed;
			if (globals::game::isVR && a_upscalemethod == UpscaleMethod::kFSR) {
				if (compatibleResourcesCreated)
					MarkVendorRuntimeResourcesReady(UpscaleMethod::kFSR);
			}
			return createResult;
		};

		bool fsrResourcesDestroyedForQuality = false;
		bool fsrResourcesRecreatedForQuality = false;
		bool fsrResourcesRetainedAfterTerminalFailure = false;
		if (qualityModeChanged || dlssPresetResourceChanged) {
			bool foveatedResourcesDestroyedForQuality = false;
			const auto destroyVRQualityResources = [&]() {
				if (!globals::game::isVR)
					return true;
				if (!foveatedResourcesDestroyedForQuality) {
					DestroyFoveatedResources();
					foveatedResourcesDestroyedForQuality = true;
				}
				return DestroyVRIntermediateTextures();
			};

			RequestHistoryReset();
			if (dlssResourceSettingsChanged) {
				if (globals::game::isVR && a_upscalemethod == UpscaleMethod::kDLSS) {
					const bool relatchAlreadyRebuiltDLSS =
						previousUpscaleMode == UpscaleMethod::kDLSS &&
						vrDLSSSettingsRelatched.exchange(false, std::memory_order_acq_rel);
					pendingDLSSHistoryReset.store(true, std::memory_order_relaxed);
					// Feature 18's upscaling bit is immutable handle state.  Retire
					// its slots at the DLSS/DLAA boundary even when Render Scale is
					// disabled, so a failed native-mode attempt cannot latch out the
					// subsequent return to scaled DLSS.
					if (neuralFeatureUpscalingModeChanged &&
						!relatchAlreadyRebuiltDLSS) {
						DestroyFoveatedResources();
						foveatedResourcesDestroyedForQuality = true;
					}
					// Match PL3.14 for ordinary Render Scale-off DLSS option
					// changes: the feature consumes the new options with a
					// history reset and retains its per-eye resources. Only a
					// Render Scale-owned physical transition needs the newer
					// vendor/common resource rebuild. Destroying those resources
					// from the ordinary CheckResources path leaves one submitted
					// eye frame without its normal output/HAM-clear pass.
					if (renderScaleTransitionRelevant && !relatchAlreadyRebuiltDLSS) {
						MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
						if (!destroyVRQualityResources())
							return false;
					}
				}
				if (!(globals::game::isVR && previousUpscaleMode == UpscaleMethod::kDLSS && a_upscalemethod == UpscaleMethod::kDLSS))
					streamline.InvalidateDLSSOptionsCache();
				if (!dlssOptionSettingsChanged && qualityModeChanged && a_upscalemethod != UpscaleMethod::kDLSS &&
					!destroyVRQualityResources())
					return false;
			} else if (fsrQualityModeChanged) {
				vrDLSSSettingsRelatched.store(false, std::memory_order_release);
				if (!retainTerminalInactiveFSRResources) {
					if (!destroyVRQualityResources())
						return false;
					if (vrFSRQualityChangeCanPreserveResources) {
						RequestHistoryReset();
					} else {
						const auto destroyResult = fidelityFX.DestroyFSRResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
						if (globals::game::isVR &&
							destroyResult == FidelityFX::LifecycleResult::Ready) {
							VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
								GetVRRenderScaleTransitionSnapshot().targetEpoch,
								VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
									ProviderInvalidation,
								static_cast<uint32_t>(UpscaleMethod::kFSR));
						}
#endif
						if (!acceptFSRResourceLifecycleResult(
								destroyResult,
								"quality-change FSR resource teardown")) {
							return false;
						}
						if (a_upscalemethod != UpscaleMethod::kFSR)
							ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, true);
						fsrResourcesDestroyedForQuality = true;
					}
					if (a_upscalemethod == UpscaleMethod::kFSR && !vrFSRQualityChangeCanPreserveResources) {
						const auto createResult = createFSRResourcesWhenSafe();
						if (!acceptFSRResourceLifecycleResult(
								createResult,
								"quality-change FSR resource creation"))
							return false;
						fsrResourcesRecreatedForQuality = true;
					}
				}
			} else {
				vrDLSSSettingsRelatched.store(false, std::memory_order_release);
			}
		} else {
			vrDLSSSettingsRelatched.store(false, std::memory_order_release);
		}

		// Destroy previous vendor resources even for Native AA/DLAA, where the method is selected
		// but IsUpscalingActive() is false because the render scale is 1:1.
		if (upscaleModeChanged) {
			if (previousVendorUpscalerSelected) {
				if (previousUpscaleMode == UpscaleMethod::kDLSS) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					const bool hadDLSSResources =
						globals::game::isVR &&
						streamline.HasDLSSResourcesPendingTeardown();
#endif
					const auto dlssTeardownResult = streamline.DestroyDLSSResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (hadDLSSResources &&
						(dlssTeardownResult ==
								Streamline::DLSSResourceTeardownResult::Ready ||
							dlssTeardownResult ==
								Streamline::DLSSResourceTeardownResult::FailedAfterMutation)) {
						VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
							GetVRRenderScaleTransitionSnapshot().targetEpoch,
							VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
								ProviderInvalidation,
							static_cast<uint32_t>(UpscaleMethod::kDLSS));
					}
#endif
					if (globals::game::isVR) {
						const auto resetResult = HandleVRDLSSResourceTeardownResult(
							dlssTeardownResult,
							0,
							"upscale method teardown",
							"upscale method DLSS resource teardown");
						if (resetResult != VRVendorResourceResetResult::Ready)
							return false;
					} else if (dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Ready) {
						ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, true);
					} else {
						if (dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Failed ||
							dlssTeardownResult == Streamline::DLSSResourceTeardownResult::FailedAfterMutation) {
							MarkSubmitStageDeviceLostIfDeviceRemoved("upscale method DLSS resource teardown");
						}
						return false;
					}
				} else if (previousUpscaleMode == UpscaleMethod::kFSR &&
						   !fsrResourcesDestroyedForQuality &&
						   retainTerminalInactiveFSRResources) {
					fsrResourcesRetainedAfterTerminalFailure = true;
				} else if (previousUpscaleMode == UpscaleMethod::kFSR && !fsrResourcesDestroyedForQuality) {
					auto pollResult = FidelityFX::LifecycleResult::Ready;
					if (renderScaleTransitionRelevant)
						pollResult = fidelityFX.PollFSRResourceTeardownReady("upscale method FSR resource teardown");
					if (!acceptFSRResourceLifecycleResult(
							pollResult,
							"upscale-method FSR resource drain")) {
						return false;
					}
#ifdef DEVBENCH_BRIDGE_ENABLED
					const bool hadFSRResources =
						globals::game::isVR && fidelityFX.HasFSRResources();
#endif
					const auto destroyResult = fidelityFX.DestroyFSRResources(!renderScaleTransitionRelevant);
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (hadFSRResources &&
						destroyResult == FidelityFX::LifecycleResult::Ready) {
						VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
							GetVRRenderScaleTransitionSnapshot().targetEpoch,
							VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
								ProviderInvalidation,
							static_cast<uint32_t>(UpscaleMethod::kFSR));
					}
#endif
					if (!acceptFSRResourceLifecycleResult(
							destroyResult,
							"upscale-method FSR resource teardown")) {
						return false;
					}
					ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, true);
				}

				if (globals::game::isVR &&
					!fsrResourcesDestroyedForQuality &&
					!fsrResourcesRetainedAfterTerminalFailure &&
					!DestroyVRIntermediateTextures())
					return false;
			}
			DestroyUpscalingTextureResources(a_upscalemethod);

			if (a_upscalemethod == UpscaleMethod::kFSR && !fsrResourcesRecreatedForQuality) {
				const auto createResult = createFSRResourcesWhenSafe();
				if (!acceptFSRResourceLifecycleResult(
						createResult,
						"upscale-method FSR resource creation"))
					return false;
				fsrResourcesRecreatedForQuality = true;
			}
		}

		// Create new upscaling method resources
		if (upscaleModeChanged) {
			CreateUpscalingTextureResources(a_upscalemethod);
		}

		// Host FSR3 and runtime upscaler providers keep separate temporal state.
		// Ordinary path changes rebuild; provider quarantine may retain a compatible
		// host context and reset its history while the runtime path falls back.
		if (!upscaleModeChanged && fsrColorContractReplacementReady && !fsrResourcesRecreatedForQuality) {
			const auto destroyResult = fidelityFX.DestroyFSRResources();
			if (!acceptFSRResourceLifecycleResult(destroyResult, "colour-contract FSR resource teardown"))
				return false;
			const auto createResult = createFSRResourcesWhenSafe();
			if (!acceptFSRResourceLifecycleResult(createResult, "colour-contract FSR resource creation"))
				return false;
			fsrResourcesRecreatedForQuality = true;
			RequestHistoryReset();
		} else if (!upscaleModeChanged && fsrRuntimePathChanged && a_upscalemethod == UpscaleMethod::kFSR && !fsrResourcesRecreatedForQuality) {
			if (!runtimeFailureFallbackCanPreserveHostFSR) {
				const auto destroyResult = fidelityFX.DestroyFSRResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (globals::game::isVR &&
					destroyResult == FidelityFX::LifecycleResult::Ready) {
					VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
						GetVRRenderScaleTransitionSnapshot().targetEpoch,
						VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
							ProviderInvalidation,
						static_cast<uint32_t>(UpscaleMethod::kFSR));
				}
#endif
				if (!acceptFSRResourceLifecycleResult(
						destroyResult,
						"runtime-path FSR resource teardown")) {
					return false;
				}
				const auto createResult = createFSRResourcesWhenSafe();
				if (!acceptFSRResourceLifecycleResult(
						createResult,
						"runtime-path FSR resource creation"))
					return false;
				fsrResourcesRecreatedForQuality = true;
			}
			RequestHistoryReset();
		} else if (!upscaleModeChanged && (fsrRuntimeFsr4ConfiguredChanged || fsrRuntimeVersionChanged) && a_upscalemethod == UpscaleMethod::kFSR && !fsrResourcesRecreatedForQuality) {
			if (fsrRuntimeFsr4ConfiguredChanged || !fidelityFX.IsRuntimeFsr4FailureLatched()) {
				const auto resetResult = fidelityFX.ResetRuntimeUpscalerResources(true);
				if (!acceptFSRResourceLifecycleResult(
						resetResult,
						"runtime-provider FSR resource reset")) {
					return false;
				}
				if (globals::game::isVR && !canPreserveFSRResourcesForCurrentVRPlan()) {
					const auto createResult = createFSRResourcesWhenSafe();
					if (!acceptFSRResourceLifecycleResult(
							createResult,
							"runtime-provider FSR compatible resource creation")) {
						return false;
					}
					fsrResourcesRecreatedForQuality = true;
				}
				MarkVendorRuntimeResourcesReady(UpscaleMethod::kFSR);
			}
			RequestHistoryReset();
		} else if (!upscaleModeChanged && fsrRuntimeFoveatedLayoutChanged && !fsrResourcesRecreatedForQuality) {
			// Keep runtime contexts alive; the dispatch reset flag is enough for layout-only temporal changes.
			RequestHistoryReset();
		}

		if (upscaleModeChanged || foveatedDispatchChanged) {
			if (!foveatedDispatchCurrent)
				DestroyFoveatedResources();
		}

		if ((upscaleModeChanged || foveatedDispatchChanged || peripheryTAAChanged) && !peripheryTAACurrent) {
			DestroyPeripheryTAAResources();
		}

		syncResourceChangeTracking();
		vrRenderScaleResourceTrackingSyncPending.store(false, std::memory_order_release);
	} else if (vrRenderScaleResourceTrackingSyncPending.load(std::memory_order_acquire)) {
		vrDLSSSettingsRelatched.store(false, std::memory_order_release);
		vrRenderScaleResourceTrackingSyncPending.store(false, std::memory_order_release);
	}

	if (!AreCommonVendorTexturesReady(a_upscalemethod)) {
		const bool vrRelatchRecoveryRelevant =
			globals::game::isVR &&
			(IsVRRenderScaleTransitionSafetyRelevant(*this, a_upscalemethod) ||
				pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
				perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire));
		const bool deferForVRRenderScaleRelatch =
			vrRelatchRecoveryRelevant &&
			(pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
				perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
				HasPendingVRVendorRuntimeReset(*this, a_upscalemethod));

		if (deferForVRRenderScaleRelatch) {
			return false;
		}

		const uint64_t commonResourceRequestKey =
			BuildCommonResourceRecoveryRequestKey(*this, a_upscalemethod);
		if (commonResourceFailureRequestKey &&
			*commonResourceFailureRequestKey != commonResourceRequestKey) {
			commonResourceFailureRequestKey.reset();
		}
		const bool sameTerminalRequest =
			commonResourceFailureRequestKey &&
			*commonResourceFailureRequestKey == commonResourceRequestKey;
		if (!VRVendorRelatchPolicy::CanAttemptCommonResourceRecovery({
				.resourcesMissing = true,
				.lifecycleOwnerActive = deferForVRRenderScaleRelatch,
				.deviceLost = IsSubmitStageDeviceLost(),
				.sameTerminalRequest = sameTerminalRequest,
			})) {
			return false;
		}

		const auto latchMissingCommonFailure = [&](const char* a_reason) {
			commonResourceFailureRequestKey = commonResourceRequestKey;
			if (a_upscalemethod == UpscaleMethod::kDLSS)
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
			else if (a_upscalemethod == UpscaleMethod::kFSR) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
				fsrResourceFailureRequestKey = fsrResourceRequestKey;
			}
			RecordVRVendorRuntimeLifecycle(
				a_upscalemethod,
				VRVendorRuntimeLifecyclePhase::Failed,
				GetVRVendorEvaluationContractGeneration(a_upscalemethod),
				a_reason);
		};

		try {
			logger::debug("[Upscaling] Recreating missing common texture resources for method {}", magic_enum::enum_name(a_upscalemethod));
			DestroyCommonUpscalingTextures();
			CreateUpscalingTextureResources(a_upscalemethod);
			if (!AreCommonVendorTexturesReady(a_upscalemethod)) {
				if (vrRelatchRecoveryRelevant) {
					latchMissingCommonFailure("missing common texture recreation incomplete");
					logger::error(
						"[VRRenderScale] Common texture recreation for {} returned an incomplete or dimension-incompatible set; latched the unchanged request terminal.",
						magic_enum::enum_name(a_upscalemethod));
					return false;
				}
				throw std::runtime_error("common upscaling texture recreation returned an incomplete set");
			}
			commonResourceFailureRequestKey.reset();
		} catch (const std::exception& e) {
			if (vrRelatchRecoveryRelevant) {
				if (MarkSubmitStageDeviceLostIfNeeded(e, "missing common texture recreation"))
					return false;

				latchMissingCommonFailure("missing common texture recreation failed");
				logger::warn(
					"[VRRenderScale] Common texture recreation for {} failed; latched the unchanged request terminal: {}",
					magic_enum::enum_name(a_upscalemethod),
					e.what());
				return false;
			}
			throw;
		} catch (...) {
			if (vrRelatchRecoveryRelevant) {
				if (MarkSubmitStageDeviceLostIfDeviceRemoved("missing common texture recreation"))
					return false;

				latchMissingCommonFailure("missing common texture recreation failed");
				logger::warn(
					"[VRRenderScale] Common texture recreation for {} failed; latched the unchanged request terminal after an unknown failure",
					magic_enum::enum_name(a_upscalemethod));
				return false;
			}
			throw;
		}
	}
	commonResourceFailureRequestKey.reset();
	PublishCommonVendorResourceContract(a_upscalemethod);
	if (IsVendorUpscalingMethod(a_upscalemethod) &&
		!IsCommonVendorResourceContractCurrent(a_upscalemethod)) {
		return false;
	}

	resourceCheckLastCompletedFrame = GetFrameScopedUpscalingWorkFrame();
	resourceCheckLastCompletedMethod = a_upscalemethod;
	resourceCheckLastCompletedGateState = GetVRVendorEffectiveWorkGateState();
	resourceCheckStable = true;
	resourceCheckStableMethod = a_upscalemethod;
	resourceCheckStableKey = BuildResourceCheckStableKey(*this, a_upscalemethod);
	return true;
}

bool Upscaling::EnsureResourcesCurrent(UpscaleMethod a_upscalemethod)
{
	if (ShouldDeferVRVendorLifecycleMutation()) {
		return false;
	}
	if (ShouldReuseOrdinarySaveResources()) {
		return !HasPendingVRVendorRuntimeReset(*this, a_upscalemethod) &&
		       !HasPendingVRUpscalingTransition() &&
		       IsVendorRuntimeReadyForActiveContract(a_upscalemethod) &&
		       IsCommonVendorResourceContractCurrent(a_upscalemethod);
	}

	const uint32_t currentFrame = GetFrameScopedUpscalingWorkFrame();
	const uint64_t currentGateState = GetVRVendorEffectiveWorkGateState();
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto fsrColorContractReplacementState =
		a_upscalemethod == UpscaleMethod::kFSR ?
			fidelityFX.GetDevBenchFsrColorContractReplacementState() :
			FSRColorContractPolicy::ReplacementState::None;
	const bool pendingFsrColorContractReplacement =
		fsrColorContractReplacementState != FSRColorContractPolicy::ReplacementState::None;
	const bool fsrColorContractReplacementReady =
		fsrColorContractReplacementState == FSRColorContractPolicy::ReplacementState::Ready;
#else
	constexpr bool pendingFsrColorContractReplacement = false;
	constexpr bool fsrColorContractReplacementReady = false;
#endif
	if (currentFrame != std::numeric_limits<uint32_t>::max() &&
		resourceCheckLastCompletedFrame == currentFrame &&
		resourceCheckLastCompletedMethod == a_upscalemethod &&
		resourceCheckLastCompletedGateState == currentGateState &&
		!fsrColorContractReplacementReady) {
		return true;
	}

	const bool fsrResetPending = pendingFSRReset.load(std::memory_order_acquire);
	const bool inactiveFSRResourcesPendingTeardown =
		a_upscalemethod != UpscaleMethod::kFSR &&
		fidelityFX.HasFSRResourcesPendingTeardown();
	const bool retainTerminalInactiveFSRResources =
		a_upscalemethod != UpscaleMethod::kFSR &&
		(fsrResetPending || inactiveFSRResourcesPendingTeardown) &&
		ShouldRetainInactiveFSROwnership(*this, a_upscalemethod);
	const bool pendingFSRResetBlocksStableCheck =
		fsrResetPending && !retainTerminalInactiveFSRResources;
	const bool fsrResourcesNeedRetirement =
		inactiveFSRResourcesPendingTeardown && !retainTerminalInactiveFSRResources;
	if (resourceCheckStable &&
		resourceCheckStableMethod == a_upscalemethod &&
		!pendingDLSSReset.load(std::memory_order_acquire) &&
		!pendingFSRResetBlocksStableCheck &&
		!fsrResourcesNeedRetirement &&
		!pendingFsrColorContractReplacement &&
		!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
		!perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) &&
		!vrRenderScaleResourceTrackingSyncPending.load(std::memory_order_acquire) &&
		!HasPendingVRUpscalingTransition() &&
		IsCommonVendorResourceContractCurrent(a_upscalemethod)) {
		const uint64_t stableKey = BuildResourceCheckStableKey(*this, a_upscalemethod);
		if (resourceCheckStableKey == stableKey) {
			resourceCheckLastCompletedFrame = currentFrame;
			resourceCheckLastCompletedMethod = a_upscalemethod;
			resourceCheckLastCompletedGateState = currentGateState;
			return true;
		}
	}

	return CheckResources(a_upscalemethod);
}

ID3D11ComputeShader* Upscaling::GetEncodeTexturesCS()
{
	auto upscaleMethod = GetRuntimeUpscaleMethod();
	uint methodIndex = (uint)upscaleMethod;

	// FSR runtime sharing and VR require typed R32_FLOAT depth instead of the
	// game's typeless depth allocation.
	if (upscaleMethod == UpscaleMethod::kFSR &&
		(globals::game::isVR || runtimeFsrDepthTexture)) {
		return encodeTexturesCSDepthOutput.Get(
			L"Data/Shaders/Upscaling/EncodeTexturesCS.hlsl", { { "FSR", "" }, { "DEPTH_OUTPUT", "" } }, "cs_5_0",
			"main", "Upscaling::EncodeTexturesDepthOutputCS");
	}

	const auto getShader = [&](std::initializer_list<std::pair<const char*, const char*>> defines) {
		return encodeTexturesCS[methodIndex].Get(
			L"Data/Shaders/Upscaling/EncodeTexturesCS.hlsl", defines, "cs_5_0",
			"main", "Upscaling::EncodeTexturesCS");
	};
	switch (upscaleMethod) {
	case UpscaleMethod::kDLSS:
		if (globals::game::isVR)
			return getShader({ { "DLSS", "" }, { "DEPTH_OUTPUT", "" } });
		return getShader({ { "DLSS", "" } });
	case UpscaleMethod::kFSR:
		return getShader({ { "FSR", "" } });
	default:
		return getShader({});
	}
}

ID3D11PixelShader* Upscaling::GetDepthRefractionUpscalePS()
{
	return depthRefractionUpscalePS.Get(
		L"Data/Shaders/Upscaling/DepthRefractionUpscalePS.hlsl",
		{ { "PSHADER", "" } }, "ps_5_0", "main",
		"Upscaling::DepthRefractionUpscalePS");
}

ID3D11PixelShader* Upscaling::GetUnderwaterMaskUpscalePS(UnderwaterMaskUpscaleVariant a_variant)
{
	auto& shader = a_variant == UnderwaterMaskUpscaleVariant::RawDepthNoStencil     ? underwaterMaskUpscaleRawDepthNoStencilPS :
	               a_variant == UnderwaterMaskUpscaleVariant::DynamicDepthNoStencil ? underwaterMaskUpscaleDynamicDepthNoStencilPS :
	                                                                                  underwaterMaskUpscalePS;
	if (ShouldReuseOrdinarySaveResources() && !shader)
		return nullptr;
	const auto getShader = [&](std::initializer_list<std::pair<const char*, const char*>> defines) {
		return shader.Get(
			L"Data/Shaders/Upscaling/UnderwaterMaskUpscalePS.hlsl", defines,
			"ps_5_0", "main", "Upscaling::UnderwaterMaskUpscalePS");
	};
	if (globals::game::isVR) {
		if (UnderwaterMaskUpscaleVariantUsesRawSceneDepth(a_variant))
			return getShader({ { "PSHADER", "" }, { "VR", "" }, { "NO_HMD_STENCIL_MASK", "" }, { "RAW_SCENE_DEPTH", "" } });
		if (UnderwaterMaskUpscaleVariantUsesDynamicSceneDepth(a_variant))
			return getShader({ { "PSHADER", "" }, { "VR", "" }, { "NO_HMD_STENCIL_MASK", "" }, { "DYNAMIC_SCENE_DEPTH", "" } });
		if (UnderwaterMaskUpscaleVariantUsesNoHMDStencil(a_variant))
			return getShader({ { "PSHADER", "" }, { "VR", "" }, { "NO_HMD_STENCIL_MASK", "" } });
		return getShader({ { "PSHADER", "" }, { "VR", "" } });
	}
	return getShader({ { "PSHADER", "" } });
}

ID3D11PixelShader* Upscaling::GetCameraMotionVectorsPS()
{
	if (globals::game::isVR)
		return cameraMotionVectorsPS.Get(
			L"Data/Shaders/Upscaling/CameraMotionVectorsPS.hlsl", { { "PSHADER", "" }, { "VR", "" } },
			"ps_5_0", "main", "Upscaling::CameraMotionVectorsPS");
	return cameraMotionVectorsPS.Get(
		L"Data/Shaders/Upscaling/CameraMotionVectorsPS.hlsl", { { "PSHADER", "" } },
		"ps_5_0", "main", "Upscaling::CameraMotionVectorsPS");
}

ID3D11VertexShader* Upscaling::GetUpscaleVS()
{
	if (ShouldReuseOrdinarySaveResources() && !upscaleVS)
		return nullptr;
	return upscaleVS.Get(
		L"Data/Shaders/Upscaling/UpscaleVS.hlsl", { { "VSHADER", "" } },
		"vs_5_0", "main", "Upscaling::FullscreenVS");
}

ID3D11ComputeShader* Upscaling::GetFoveatedPeripheryCS()
{
	return foveatedPeripheryCS.Get(
		L"Data/Shaders/Upscaling/FoveatedPeripheryCS.hlsl", {}, "cs_5_0",
		"main", "Upscaling::FoveatedPeripheryCS");
}

ID3D11ComputeShader* Upscaling::GetFoveatedCenterBlendCS(DXGI_FORMAT outputFormat)
{
	const auto outputType = UpscalingComposite::GetOutputType(outputFormat);
	if (outputType == UpscalingComposite::OutputType::Unsupported)
		return nullptr;
	const bool unormOutput = outputType == UpscalingComposite::OutputType::Unorm;
	auto& shader = unormOutput ? foveatedCenterBlendUnormCS : foveatedCenterBlendCS;
	if (ShouldReuseOrdinarySaveResources())
		return shader.get();
	if (unormOutput) {
		return shader.Get(
			L"Data/Shaders/Upscaling/FoveatedCenterBlendCS.hlsl", { { "OUTPUT_UNORM", "1" } }, "cs_5_0",
			"main", "Upscaling::FoveatedCenterBlendUnormCS");
	}
	return shader.Get(
		L"Data/Shaders/Upscaling/FoveatedCenterBlendCS.hlsl", {}, "cs_5_0",
		"main", "Upscaling::FoveatedCenterBlendCS");
}

ID3D11ComputeShader* Upscaling::GetFoveatedSpatialCompositeCS()
{
	return foveatedSpatialCompositeCS.Get(
		L"Data/Shaders/Upscaling/FoveatedSpatialCompositeCS.hlsl", {}, "cs_5_0",
		"main", "Upscaling::FoveatedSpatialCompositeCS");
}

ID3D11ComputeShader* Upscaling::GetPeripheryTAACS()
{
	return peripheryTAACS.Get(
		L"Data/Shaders/Upscaling/PeripheryTAACS.hlsl", {}, "cs_5_0",
		"main", "Upscaling::PeripheryTAACS");
}

ID3D11ComputeShader* Upscaling::GetSubmitStageStretchCS()
{
	if (ShouldReuseOrdinarySaveResources())
		return submitStageStretchCS.get();
	return submitStageStretchCS.Get(
		L"Data/Shaders/Upscaling/SubmitStageStretchCS.hlsl", {}, "cs_5_0",
		"main", "Upscaling::SubmitStageStretchCS");
}

ID3D11PixelShader* Upscaling::GetVRDesktopMirrorBlitPS()
{
	return vrDesktopMirrorBlitPS.Get(
		L"Data/Shaders/Upscaling/VRDesktopMirrorBlitPS.hlsl", {}, "ps_5_0",
		"main", "Upscaling::VRDesktopMirrorBlitPS");
}

ID3D11PixelShader* Upscaling::GetVRMenuLayerCompositePS() noexcept
{
	vrMenuShaders.RequestPreparation();
	return vrMenuShaders.Get().composite.get();
}

void Upscaling::ServiceVRMenuShaders()
{
	if (!vrMenuShaders.NeedsService())
		return;
	if (!globals::shaderCache || !globals::state || !globals::d3d::device ||
		!globals::shaderCache->IsEnabled() || globals::state->IsSaveLoadSafeModeActive() ||
		IsSubmitStageDeviceLost() || !IsVRMenuTransportContractPresent()) {
		vrMenuShaders.Suspend();
		return;
	}
	try {
		vrMenuShaders.Service([] { return Util::CaptureShaderCompileContext(); },
			[](auto work) { return globals::shaderCache->compilationPool.submit_task(std::move(work)); },
			globals::shaderCache->managementJthread.get_stop_token());
	} catch (const std::exception& e) {
		logger::warn("[VRMenuComposite] Background shader preparation failed; retaining native UI: {}", e.what());
		(void)MarkSubmitStageDeviceLostIfNeeded(e, "VR menu background shader preparation");
	} catch (...) {
		logger::warn("[VRMenuComposite] Background shader preparation failed; retaining native UI");
		(void)MarkSubmitStageDeviceLostIfDeviceRemoved("VR menu background shader preparation");
	}
}

bool UpscalingTextures::TextureSourceDescription::Capture(ID3D11Resource* a_source)
{
	if (Matches(a_source))
		return true;
	TextureSourceDescription captured;
	if (!TryGetTexture2DDesc(a_source, captured.desc_, &captured.texture_)) {
		*this = {};
		return false;
	}
	captured.source_ = a_source;
	*this = std::move(captured);
	return true;
}

bool UpscalingTextures::VRInputSourceDescriptions::Capture(ID3D11Resource* a_color, ID3D11Resource* a_motion,
	ID3D11Resource* a_reactive, ID3D11Resource* a_transparency)
{
	if (Matches(a_color, a_motion, a_reactive, a_transparency))
		return true;
	VRInputSourceDescriptions captured;
	if (!captured.color.Capture(a_color) || !captured.motion.Capture(a_motion) ||
		!captured.reactive.Capture(a_reactive) || !captured.transparency.Capture(a_transparency)) {
		*this = {};
		return false;
	}
	*this = std::move(captured);
	return true;
}

eastl::unique_ptr<Texture2D> Upscaling::CreateTextureFromSource(ID3D11Resource* src, uint32_t width, uint32_t height,
	bool copyBindFlags, bool createSRV, bool createUAV, const char* name, bool createRTV, bool shareWithRuntime, DXGI_FORMAT formatOverride,
	const UpscalingTextures::TextureSourceDescription* sourceDescription)
{
	D3D11_TEXTURE2D_DESC srcDesc;
	if (sourceDescription && sourceDescription->Matches(src))
		srcDesc = sourceDescription->Desc();
	else
		static_cast<ID3D11Texture2D*>(src)->GetDesc(&srcDesc);
	const DXGI_FORMAT textureFormat = formatOverride != DXGI_FORMAT_UNKNOWN ?
	                                      formatOverride :
	                                      srcDesc.Format;

	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = textureFormat;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = copyBindFlags ? srcDesc.BindFlags : (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
	if (createRTV)
		desc.BindFlags |= D3D11_BIND_RENDER_TARGET;

	auto tex = CreateUpscalingTexture(desc, name, shareWithRuntime);

	if (createSRV) {
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		srvDesc.Format = textureFormat;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = 1;
		tex->CreateSRV(srvDesc);
	}
	if (createUAV) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
		uavDesc.Format = textureFormat;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
		uavDesc.Texture2D.MipSlice = 0;
		tex->CreateUAV(uavDesc);
	}
	if (createRTV) {
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
		rtvDesc.Format = textureFormat;
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		rtvDesc.Texture2D.MipSlice = 0;
		tex->CreateRTV(rtvDesc);
	}
	return tex;
}
