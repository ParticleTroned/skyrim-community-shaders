#pragma once

#include <cstdint>

namespace UpscalingContracts
{
	template <class Matrix, class Vector>
	struct SubmitEyeCamera
	{
		Matrix viewInverse{};
		Matrix projectionUnjittered{};
		Matrix viewProjectionUnjittered{};
		Matrix previousViewProjectionUnjittered{};
		Vector position{};
		Vector previousPosition{};
	};
}
