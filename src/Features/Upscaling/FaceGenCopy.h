#pragma once

#include <cstdint>

namespace UpscalingFaceGen
{
	/** @brief Guard FaceGen's texture-copy call when its native target matches the runtime. */
	void Install(std::uintptr_t a_updateFunction);
}
