#pragma once

#include "VRRelatchTypes.h"
#include "VRRenderScaleResourceTypes.h"
#include <cstdint>

namespace UpscalingContracts
{
	struct VRRenderScaleDesiredProfile
	{
		bool pending = false;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t preparationOptionsGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		// Persisted user intent, retained while native-quality modes force the
		// physical render-scale path inactive.
		bool renderScaleModePreference = false;
		bool renderScaleModeEnabled = false;
		uint32_t dlssPreset = kDLSSPresetK;
		bool perfModeEnabled = false;
		bool fsr4RuntimeEnabled = false;
		uint32_t dlssSharpener = static_cast<uint32_t>(DLSSSharpenerMode::RCAS);
		float dlssSharpness = 0.0f;
		float fsrSharpness = 0.0f;
		uint32_t queuedFrame = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		bool directMenuEdit = false;
		VRVendorRelatchPolicy::StartupNativeFallbackControlAction
			startupNativeFallbackControlAction =
				VRVendorRelatchPolicy::StartupNativeFallbackControlAction::PassThrough;
		bool stabilizerDoorHandoff = false;
		uint64_t stabilizerDoorHandoffSerial = 0;

		bool HasPendingSettings() const
		{
			return pending;
		}
	};

	enum class VRRenderScaleRequestQueueDisposition : uint8_t
	{
		Rejected,
		Deferred,
		Coalesced,
		Published
	};

	struct VRRenderScaleRequestQueueResult
	{
		VRRenderScaleRequestQueueDisposition disposition =
			VRRenderScaleRequestQueueDisposition::Rejected;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;

		[[nodiscard]] bool Accepted() const
		{
			return disposition != VRRenderScaleRequestQueueDisposition::Rejected &&
			       requestID != 0 &&
			       transitionEpoch != 0;
		}

		[[nodiscard]] bool Published() const
		{
			return disposition == VRRenderScaleRequestQueueDisposition::Published;
		}

		[[nodiscard]] bool Deferred() const
		{
			return disposition == VRRenderScaleRequestQueueDisposition::Deferred;
		}
	};

	enum class UpscalingTransitionApplyDisposition : uint8_t
	{
		Rejected,
		NoChange,
		AppliedSynchronously,
		Queued,
		Deferred,
		Coalesced
	};

	enum class UpscalingTransitionApplyRejection : uint8_t
	{
		None,
		OpenComposite,
		StartupNativeFallback,
		TransitionOwnership,
		QueueRejected,
		NeuralRenderScaleRequired
	};

	struct UpscalingTransitionApplyResult
	{
		UpscalingTransitionApplyDisposition disposition =
			UpscalingTransitionApplyDisposition::Rejected;
		UpscalingTransitionApplyRejection rejection =
			UpscalingTransitionApplyRejection::None;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
	};

	struct VRRenderScaleRelatchSignature
	{
		bool valid = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		bool renderScaleActive = false;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
	};

	struct VRRenderScaleProfileSnapshot
	{
		bool valid = false;
		bool active = false;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t preparationOptionsGeneration = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t dlssSharpener = static_cast<uint32_t>(DLSSSharpenerMode::RCAS);
		float dlssSharpness = 0.0f;
		float fsrSharpness = 0.0f;
		float renderScale = 1.0f;
		bool renderScaleModePreference = false;
		bool renderScaleModeEnabled = false;
		bool perfModeEnabled = false;
		bool fsr4RuntimeEnabled = false;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t queuedFrame = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		bool directMenuEdit = false;
		bool stabilizerDoorHandoff = false;
		uint64_t stabilizerDoorHandoffSerial = 0;
		VRRenderScaleResourceKey resources{};
	};

	struct VRRenderScaleBootSnapshot
	{
		bool valid = false;
		bool active = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		float renderScale = 1.0f;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		bool renderScaleEnabled = false;
		bool perfModeEnabled = false;
		bool submitStageVendorAllowed = false;
		uint32_t generation = 0;
	};
}
