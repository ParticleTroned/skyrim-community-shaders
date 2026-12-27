#include "VRRenderScaleContractChecks.h"
#include <algorithm>

namespace UpscalingDetail
{
	bool HasSameVRRenderScaleRequestTarget(
		const UpscalingContracts::VRRenderScaleDesiredProfile& a_left,
		const UpscalingContracts::VRRenderScaleDesiredProfile& a_right)
	{
		return a_left.method == a_right.method &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.renderScaleModePreference == a_right.renderScaleModePreference &&
		       a_left.renderScaleModeEnabled == a_right.renderScaleModeEnabled &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.perfModeEnabled == a_right.perfModeEnabled &&
		       a_left.fsr4RuntimeEnabled == a_right.fsr4RuntimeEnabled &&
		       a_left.dlssSharpener == a_right.dlssSharpener &&
		       a_left.dlssSharpness == a_right.dlssSharpness &&
		       a_left.fsrSharpness == a_right.fsrSharpness &&
		       a_left.startupNativeFallbackControlAction == a_right.startupNativeFallbackControlAction;
	}

	bool HasSameVRRenderScaleResourceKey(
		const UpscalingContracts::VRRenderScaleResourceKey& a_left,
		const UpscalingContracts::VRRenderScaleResourceKey& a_right)
	{
		return a_left.valid == a_right.valid &&
		       a_left.active == a_right.active &&
		       a_left.method == a_right.method &&
		       a_left.backend == a_right.backend &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       a_left.contextCount == a_right.contextCount &&
		       a_left.foveatedVendorDispatch == a_right.foveatedVendorDispatch &&
		       a_left.peripheryTAA == a_right.peripheryTAA;
	}

	bool HasSameVRRenderScaleProfileContract(
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_left,
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_right)
	{
		return a_left.valid == a_right.valid &&
		       a_left.active == a_right.active &&
		       a_left.requestID == a_right.requestID &&
		       a_left.transitionEpoch == a_right.transitionEpoch &&
		       a_left.contractGeneration == a_right.contractGeneration &&
		       a_left.method == a_right.method &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.dlssSharpener == a_right.dlssSharpener &&
		       a_left.dlssSharpness == a_right.dlssSharpness &&
		       a_left.fsrSharpness == a_right.fsrSharpness &&
		       a_left.renderScale == a_right.renderScale &&
		       a_left.renderScaleModePreference == a_right.renderScaleModePreference &&
		       a_left.renderScaleModeEnabled == a_right.renderScaleModeEnabled &&
		       a_left.perfModeEnabled == a_right.perfModeEnabled &&
		       a_left.fsr4RuntimeEnabled == a_right.fsr4RuntimeEnabled &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       a_left.queuedFrame == a_right.queuedFrame &&
		       a_left.origin == a_right.origin &&
		       a_left.stabilizerDoorHandoff == a_right.stabilizerDoorHandoff &&
		       a_left.stabilizerDoorHandoffSerial ==
		           a_right.stabilizerDoorHandoffSerial &&
		       HasSameVRRenderScaleResourceKey(
				   a_left.resources,
				   a_right.resources);
	}

	bool HasMatchingVRStableResourceKey(const UpscalingContracts::VRRenderScaleProfileSnapshot& stable)
	{
		using Method = UpscalingContracts::UpscaleMethod;
		using Backend = UpscalingContracts::VRRenderScaleBackendKind;
		const auto& resources = stable.resources;
		const bool backendMatches = (stable.method == Method::kDLSS && resources.backend == Backend::DLSS) ||
		                            (stable.method == Method::kFSR && (resources.backend == Backend::FSRHost ||
																		  resources.backend == Backend::FSRRuntime || resources.backend == Backend::FSR4Runtime));
		return resources.valid && resources.active && resources.method == stable.method && backendMatches &&
		       resources.qualityMode == std::min(stable.qualityMode, UpscalingContracts::kQualityModeMaxIndex) &&
		       resources.dlssPreset == UpscalingContracts::ClampDLSSPresetUInt(stable.dlssPreset) &&
		       resources.renderEyeWidth == stable.renderEyeWidth && resources.renderEyeHeight == stable.renderEyeHeight &&
		       resources.displayEyeWidth == stable.displayEyeWidth && resources.displayEyeHeight == stable.displayEyeHeight &&
		       resources.contextCount == 2u;
	}

	bool HasExactVRRenderScaleStableStereoPresentation(
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_stable,
		const UpscalingContracts::VRRenderScalePresentationSnapshot& a_presentation,
		uintptr_t a_deviceIdentity,
		uint64_t a_resourceRevision)
	{
		const auto& proof = a_presentation.lastVendorStereoProof;
		if (!a_stable.valid ||
			!a_stable.active ||
			a_stable.transitionEpoch == 0 ||
			a_stable.contractGeneration == 0 ||
			a_stable.renderEyeWidth == 0 ||
			a_stable.renderEyeHeight == 0 ||
			a_stable.displayEyeWidth == 0 ||
			a_stable.displayEyeHeight == 0 ||
			a_deviceIdentity == 0 || a_resourceRevision == 0 ||
			(a_stable.method != UpscalingContracts::UpscaleMethod::kDLSS &&
				a_stable.method != UpscalingContracts::UpscaleMethod::kFSR) ||
			!proof.valid) {
			return false;
		}

		// Generation identity and the packet's strong resource ownership are the
		// durability proof. An age gate would recreate fixed-frame menu gaps.
		return proof.transitionEpoch == a_stable.transitionEpoch &&
		       proof.contractGeneration == a_stable.contractGeneration &&
		       proof.deviceIdentity == a_deviceIdentity &&
		       proof.resourceRevision == a_resourceRevision &&
		       proof.method == a_stable.method &&
		       proof.inputWidth == a_stable.renderEyeWidth &&
		       proof.inputHeight == a_stable.renderEyeHeight &&
		       proof.outputWidth == a_stable.displayEyeWidth &&
		       proof.outputHeight == a_stable.displayEyeHeight;
	}
}
