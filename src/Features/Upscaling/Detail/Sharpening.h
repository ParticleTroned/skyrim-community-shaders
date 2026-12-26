#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/MotionSharpeningSettings.h"
#include <array>
#include <span>

namespace UpscalingDetail
{
	inline constexpr std::array<const char*, Upscaling::kDLSSSharpenerModeMaxIndex + 1> kDLSSSharpenerModeNames = {
		"Off",
		"RCAS",
		"Luma Unsharp"
	};

	const char* GetDLSSSharpenerModeName(Upscaling::DLSSSharpenerMode a_mode);

	bool DispatchDLSSSharpener(Upscaling& a_upscaling, ID3D11ShaderResourceView* a_inputSRV, ID3D11UnorderedAccessView* a_outputUAV,
		ID3D11ShaderResourceView* a_motionVectors = nullptr, std::span<const MotionSharpening::Region> a_regions = {});
}
