#pragma once

#include "RE/S/State.h"

#include <cstddef>
#include <cstdint>

namespace Util::GraphicsCamera
{
	/** Stereo camera-table prefix; the engine owns the per-eye view array. */
	struct StereoStateEntry
	{
		RE::NiCamera* referenceCamera;
		RE::BSTArray<RE::BSGraphics::ViewData> viewData;
	};
	static_assert(offsetof(StereoStateEntry, viewData) == 0x08);
}
