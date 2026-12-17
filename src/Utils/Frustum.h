#pragma once

#include <array>
#include <cstddef>

namespace Util::Frustum
{
	using Matrix = std::array<float, 16>;
	using Planes = std::array<std::array<float, 4>, 6>;

	/** Inward clip planes in the shader's row-major convention; normalization belongs to the caller. */
	inline Planes ExtractPlanes(const Matrix& matrix)
	{
		Planes result{};
		for (size_t i = 0; i < result.size(); ++i)
			for (size_t axis = 0; axis < 4; ++axis)
				result[i][axis] = i == 4 ? matrix[8 + axis] : matrix[12 + axis] + (i % 2 ? -1.0f : 1.0f) * matrix[(i / 2) * 4 + axis];
		return result;
	}
}
