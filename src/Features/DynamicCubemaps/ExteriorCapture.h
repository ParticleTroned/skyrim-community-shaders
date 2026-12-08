#pragma once

#include "ReflectionFaceSchedule.h"

#include <cstdint>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <nlohmann/json_fwd.hpp>
#endif

namespace RE
{
	class NiAVObject;
}

/** @brief Render-thread owner of the source-independent, paced outdoor reflection fallback. */
namespace ExteriorCapture
{
	using Draw = ReflectionFaceSchedule::Draw;
	using Render = void (*)(RE::NiAVObject*, const Draw&);

	/** @brief Clears changed native targets and invalidates obsolete fallback data before water draws. */
	void BeforeWater();
	/** @brief Captures missing exterior faces after native water has had its opportunity. */
	void AfterWater();
	/** @brief Schedules only the owned fallback camera; native cameras retain their complete draw stream. */
	void RenderCubemap(RE::NiAVObject* camera, const Draw& draw, Render render);
	/** @brief Queues lifecycle invalidation without touching engine objects from the caller's thread. */
	void RequestReset();
	/** @brief Reports a complete fallback cube retained between scheduled refreshes. Render thread only. */
	bool HasCapture();
	/** @brief Distinguishes a fallback render from a native water render in the completed frame. */
	bool RenderedFallback(std::uint32_t frame);
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** @brief Returns a synchronized snapshot; diagnostics do not exist in production builds. */
	nlohmann::json GetDiagnostics();
#endif
}
