#pragma once

#include "Features/Upscaling/FSRTemporalTuningSerialization.h"
#include "Features/Upscaling/FoveatedMaskCalibrationJson.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Features/Upscaling/NeuralRendering/Style.h"

#include <cmath>
#include <cstdint>
#include <format>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <tuple>

using uint = unsigned;
using json = nlohmann::json;
namespace REL
{
	struct Module
	{
		static inline bool vr = true;
		static bool IsVR() { return vr; }
	};
}
namespace logger
{
	inline unsigned warnings = 0;
	template <class... Args>
	void info(const char*, Args&&...)
	{}
	template <class... Args>
	void warn(const char*, Args&&...)
	{
		++warnings;
	}
}
struct Upscaling
{
#include "upscaling_settings_enums.h"
#include "upscaling_settings_members.h"
#include "upscaling_settings_sharpener.h"
};
#include "upscaling_settings_serialization_under_test.h"
