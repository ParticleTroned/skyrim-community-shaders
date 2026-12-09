#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace GrassCullView
{
	struct Shared
	{
		std::array<float, 48> matrixRows{};
		std::array<float, 36> planeNormals{};
	};
	struct Local
	{
		std::array<float, 16> matrixOrigins{};
		std::array<float, 12> geometryTail{};
		std::array<float, 12> planeOffsets{};
		uint32_t valid = 0, projectionModes = 0, viewIndex = 0, padding = 0;
	};
	static_assert(sizeof(Shared) == 336 && sizeof(Local) == 176);

	/** Split exact matrix rows and planes; reconstruction needs no arithmetic. */
	inline void Split(std::span<const float, 76> geometry,
		const std::array<std::array<float, 4>, 12>& planes, Shared& shared, Local& local)
	{
		for (size_t matrix = 0; matrix < 4; ++matrix) {
			std::copy_n(geometry.begin() + matrix * 16, 12, shared.matrixRows.begin() + matrix * 12);
			std::copy_n(geometry.begin() + matrix * 16 + 12, 4, local.matrixOrigins.begin() + matrix * 4);
		}
		std::copy_n(geometry.begin() + 64, 12, local.geometryTail.begin());
		for (size_t plane = 0; plane < planes.size(); ++plane) {
			std::copy_n(planes[plane].begin(), 3, shared.planeNormals.begin() + plane * 3);
			local.planeOffsets[plane] = planes[plane][3];
		}
	}
}
