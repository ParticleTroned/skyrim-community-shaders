#pragma once

#include "Features/Upscaling.h"
#include <array>

namespace UpscalingDetail
{
	uint ClampToggleUInt(uint value);

	uint ClampQualityModeUInt(uint value);

	uint ClampDLSSSharpenerModeUInt(uint value);

	Upscaling::UpscaleMethod ClampUpscaleMethod(uint value, Upscaling::UpscaleMethod maxMethod);

	inline constexpr std::array kDLSSProfileDisplayOrder = {
		Upscaling::kDLSSPresetE,
		Upscaling::kDLSSPresetF,
		Upscaling::kDLSSPresetJ,
		Upscaling::kDLSSPresetK,
		Upscaling::kDLSSPresetL,
		Upscaling::kDLSSPresetM
	};

	bool IsDefaultFoveatedMaskGeometry(const Upscaling::Settings& settings);

	void SanitizeUpscalingSettings(Upscaling::Settings& settings);
	Upscaling::Settings CaptureEffectiveVRUpscalingSettings(
		const Upscaling& a_upscaling);

}
