#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace WaterHorizon
{
	inline constexpr uint32_t HazeSegments = 96;
	inline constexpr uint32_t HazeVertexCount = HazeSegments * 6;
	inline constexpr uint8_t NativeWaterStencilMask = 2;

	/** Reject invalid projections and out-of-view water; terrain still owns depth occlusion. */
	inline bool IntersectsView(const std::array<float, 4>& farPlaneHeights, float relativeWaterHeight)
	{
		if (!std::isfinite(relativeWaterHeight) || relativeWaterHeight >= 0.0f)
			return false;
		for (const auto height : farPlaneHeights)
			if (!std::isfinite(height))
				return false;
		return *std::min_element(farPlaneHeights.begin(), farPlaneHeights.end()) < 0.0f;
	}

	/** Reject sentinel or malformed world water heights before building GPU inputs. */
	inline bool IsValidHeight(float height)
	{
		return std::isfinite(height) && std::abs(height) < 50000.0f;
	}

	/** Resolves authored LOD water without admitting excluded worlds or cyclic inheritance. */
	template <class World>
	const World* ResolveWorld(const World* world)
	{
		constexpr uint32_t maximumParents = 16;
		for (uint32_t parent = 0; world && parent < maximumParents; ++parent) {
			if (world->flags.any(World::Flag::kSmallWorld, World::Flag::kNoLODWater, World::Flag::kNoSky))
				return nullptr;
			if (!world->parentWorld || !world->parentUseFlags.any(World::ParentUseFlag::kUseLODData))
				return world->lodWater && IsValidHeight(world->lodWaterHeight) ? world : nullptr;
			world = world->parentWorld;
		}
		return nullptr;
	}

	/** Rejects invalid or oversized scaled viewports before any draw is submitted. */
	inline bool IsValidViewport(float width, float height, uint32_t targetWidth, uint32_t targetHeight)
	{
		return std::isfinite(width) && std::isfinite(height) && width > 0 && height > 0 &&
		       width <= targetWidth && height <= targetHeight;
	}
}
