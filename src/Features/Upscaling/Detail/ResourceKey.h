#pragma once

#include "Features/Upscaling.h"
#include <cmath>
#include <cstdint>
#include <optional>

namespace UpscalingDetail
{
	inline uint64_t HashResourceCheckValue(uint64_t a_hash, uint64_t a_value)
	{
		return a_hash ^ (a_value + 0x9E3779B97F4A7C15ull + (a_hash << 6) + (a_hash >> 2));
	}

	inline uint64_t QuantizeResourceCheckFloat(float a_value)
	{
		return std::isfinite(a_value) ? static_cast<uint64_t>(static_cast<int64_t>(std::llround(a_value * 100000.0f))) : 0ull;
	}

	uint64_t BuildUpscalingResourceMutationSettingsKey(const Upscaling::Settings& a_settings);

	uint64_t BuildResourceCheckStableKey(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	uint64_t BuildFSRResourceLifecycleRequestKey(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsSameTerminalFSRResourceRequest(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller);

	bool IsSameTerminalFSRResourceRequest(const Upscaling& a_upscaling, uint64_t a_requestKey);

	bool IsSameTerminalFSRResourceRequest(const Upscaling& a_upscaling);

	bool ShouldRetainInactiveFSROwnership(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_targetMethod,
		std::optional<bool> a_sameTerminalRequest = std::nullopt);
}
