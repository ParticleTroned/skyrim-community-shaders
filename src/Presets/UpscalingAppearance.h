#pragma once

#include "Features/Upscaling/MotionSharpeningPolicy.h"
#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace Presets
{
	/** Transfers only sharpening controls without reloading upscaling or VR calibration. */
	template <class Settings>
	nlohmann::json CaptureUpscalingAppearance(const Settings& settings)
	{
		return { { "sharpnessFSR", settings.sharpnessFSR }, { "sharpnessDLSS", settings.sharpnessDLSS },
			{ "dlssSharpener", settings.dlssSharpener }, { "motionAdaptiveRCAS", settings.motionAdaptiveRCAS },
			{ "motionSharpnessAdjustment", settings.motionSharpnessAdjustment }, { "motionSharpnessThreshold", settings.motionSharpnessThreshold },
			{ "motionSharpnessCap", settings.motionSharpnessCap } };
	}

	template <class Settings>
	void ApplyUpscalingAppearance(Settings& settings, const nlohmann::json& values, unsigned maximumMode)
	{
		const auto number = [&](const char* key) {
			const auto& value = values.at(key);
			if (!value.is_number() || !std::isfinite(value.get<double>()))
				throw std::runtime_error(std::string("Invalid sharpening value: ") + key);
			return value.get<double>();
		};
		const auto fsr = static_cast<float>(std::clamp(number("sharpnessFSR"), 0.0, 1.0));
		const auto dlss = static_cast<float>(std::clamp(number("sharpnessDLSS"), 0.0, 1.0));
		const auto adjustment = number("motionSharpnessAdjustment");
		const auto threshold = number("motionSharpnessThreshold");
		const auto cap = number("motionSharpnessCap");
		const auto& mode = values.at("dlssSharpener");
		const auto& adaptive = values.at("motionAdaptiveRCAS");
		if (!mode.is_number_integer() || mode.get<double>() < 0 || mode.get<double>() > maximumMode || !adaptive.is_boolean())
			throw std::runtime_error("Invalid sharpening mode");
		const auto motion = MotionSharpening::Sanitize(adaptive.get<bool>(), adjustment, threshold, cap);
		settings.sharpnessFSR = fsr;
		settings.sharpnessDLSS = dlss;
		settings.dlssSharpener = mode.get<unsigned>();
		settings.motionAdaptiveRCAS = motion.enabled;
		settings.motionSharpnessAdjustment = motion.adjustment;
		settings.motionSharpnessThreshold = motion.thresholdPixels;
		settings.motionSharpnessCap = motion.strengthCap;
	}
}
