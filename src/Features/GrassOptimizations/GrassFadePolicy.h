#pragma once

#include "Utils/Finite.h"
#include <algorithm>

namespace GrassPolicy
{
	/** @brief Share a validated duration and reciprocal under the renderer's capture lock. */
	class FadePolicy
	{
	public:
		/** @brief Retain the native zero-duration behavior and bound external settings. */
		void Update(float value)
		{
			const float validated = Util::IsFinite(value) && value >= 0 && value <= 100000 ? value : 0;
			if (validated == seconds)
				return;
			seconds = validated;
			reciprocal = seconds > 0 ? 1.0f / seconds : 0;
			if (!Util::IsFinite(reciprocal))
				reciprocal = 0;
		}

		/** @brief Evaluate an existing spawn age without restarting the group's fade. */
		float Evaluate(float age) const
		{
			if (seconds <= 0 || age >= seconds)
				return 1.0f;
			// Widen the tiny-duration fallback so reciprocal reassociation cannot overflow.
			return std::clamp(reciprocal > 0 ? age * reciprocal : static_cast<float>(static_cast<double>(age) / seconds), 0.0f, 1.0f);
		}

	private:
		float seconds = 0;
		float reciprocal = 0;
	};
}
