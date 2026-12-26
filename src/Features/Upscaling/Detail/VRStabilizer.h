#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/VR/StabilizerIntegration.h"
#include <cstdint>
#include <optional>

namespace UpscalingDetail
{
	using VRFpsStabilizerProfile = Upscaling::VRFpsStabilizerProfile;

	struct VRFpsStabilizerTransitionTarget
	{
		Upscaling::UpscaleMethod method = Upscaling::UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = Upscaling::kDLSSPresetK;
		bool renderScaleModePreference = false;
		bool renderScaleMode = false;
	};

	VRFpsStabilizerTransitionTarget ResolveVRFpsStabilizerTransitionTarget(
		const Upscaling& a_upscaling,
		const VRFpsStabilizerProfile& a_profile);

	bool MatchesVRFpsStabilizerTransitionTarget(
		Upscaling::UpscaleMethod a_method,
		bool a_renderScaleMode,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		const VRFpsStabilizerTransitionTarget& a_target);

	bool HasCurrentVRRenderScaleControllerTarget(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		Upscaling::UpscaleMethod a_method,
		bool a_renderScaleMode,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		std::optional<bool> a_fsr4RuntimeEnabled);

	bool HasVRStartupRenderScaleIntent(const Upscaling& a_upscaling);
}
