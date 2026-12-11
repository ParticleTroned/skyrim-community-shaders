#pragma once

#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <imgui.h>

namespace CSXEditor
{
	/** RGB storage with bounded HSV editing and stable hue at grey/black. */
	struct BoundedColorState
	{
		std::array<float, 3> rgb{};
		std::array<float, 3> hsv{};

		/** Retain valid channels on nonfinite input; bounds must be finite, ordered and nonnegative. */
		void SetRGB(std::array<float, 3> value, float minimum, float maximum)
		{
			for (size_t i = 0; i < rgb.size(); ++i)
				rgb[i] = Util::ClampFinite(value[i], minimum, maximum, std::clamp(rgb[i], minimum, maximum));
			const auto previous = hsv;
			ImGui::ColorConvertRGBtoHSV(rgb[0], rgb[1], rgb[2], hsv[0], hsv[1], hsv[2]);
			if (hsv[1] == 0.f || (hsv[0] == 0.f && previous[0] == 1.f))
				hsv[0] = previous[0];
			if (hsv[2] == 0.f)
				hsv[1] = previous[1];
		}

		/** Bound HSV before conversion, then enforce the RGB range using the same bounds contract. */
		void SetHSV(std::array<float, 3> value, float minimum, float maximum)
		{
			for (size_t i = 0; i < hsv.size(); ++i)
				hsv[i] = Util::ClampFinite(value[i], 0.f, i == 2 ? maximum : 1.f, hsv[i]);
			std::array<float, 3> converted;
			ImGui::ColorConvertHSVtoRGB(hsv[0], hsv[1], hsv[2], converted[0], converted[1], converted[2]);
			SetRGB(converted, minimum, maximum);
		}
	};

	struct ColorEditResult
	{
		bool changed = false;
		bool activated = false;
		bool reset = false;
	};

	/** Bounded RGB/HSV multiplier inputs, picker and reset; reports activation for undo before model writes. */
	ColorEditResult DrawBoundedColorEdit3(const char* label, float color[3], float minimum, float maximum);
}
