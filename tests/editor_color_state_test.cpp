#include "CSEditor/BoundedColorEdit.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	bool Near(float left, float right) { return std::abs(left - right) < 1e-5f; }
}

int main()
try {
	CSXEditor::BoundedColorState state;
	state.SetHSV({ .2f, 2.f, 1.f }, 0.f, 2.f);
	Require(Near(state.rgb[0], .8f) && Near(state.rgb[1], 1.f) && Near(state.rgb[2], 0.f), "Saturation must be bounded before conversion, not by clipping resulting RGB");
	state.SetHSV({ 1.f, 1.f, 2.f }, 0.f, 2.f);
	Require(state.hsv[0] == 1.f && state.rgb[0] == 2.f, "Hue endpoint and HDR brightness survive conversion");
	state.SetHSV({ .65f, .8f, 0.f }, 0.f, 2.f);
	state.SetRGB(state.rgb, 0.f, 2.f);
	Require(Near(state.hsv[0], .65f) && Near(state.hsv[1], .8f), "Black preserves both hue and saturation");
	state.SetHSV({ state.hsv[0], state.hsv[1], 1.5f }, 0.f, 2.f);
	Require(state.rgb[2] > state.rgb[0] && state.hsv[2] == 1.5f, "Increasing value restores the selected hue");
	state.SetHSV({ .3f, 0.f, 1.f }, 0.f, 2.f);
	state.SetRGB(state.rgb, 0.f, 2.f);
	Require(Near(state.hsv[0], .3f), "Grey retains hue");
	const auto before = state.rgb;
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();
	state.SetRGB({ nan, inf, -inf }, 0.f, 2.f);
	Require(state.rgb == before, "Nonfinite RGB edits preserve previous channels");
	state.SetHSV({ nan, inf, -inf }, 0.f, 2.f);
	Require(state.rgb == before, "Nonfinite HSV edits preserve previous channels");
	state.SetRGB({ -2.f, 9.f, .25f }, 0.f, 2.f);
	Require(state.rgb == std::array{ 0.f, 2.f, .25f }, "RGB input and dropped colors obey field limits");
	state.SetHSV({ -1.f, -1.f, 8.f }, .1f, 2.f);
	Require(state.rgb == std::array{ 2.f, 2.f, 2.f }, "Out-of-range HSV edits stay bounded");
	state.SetHSV({ .5f, 1.f, 0.f }, .1f, 2.f);
	Require(state.rgb == std::array{ .1f, .1f, .1f }, "Nonzero RGB minima remain enforced");
	for (int hue = 0; hue <= 100; ++hue) {
		for (int saturation = 0; saturation <= 10; ++saturation) {
			state.SetHSV({ hue / 100.f, saturation / 10.f, 1.75f }, 0.f, 2.f);
			const auto original = state.rgb;
			CSXEditor::BoundedColorState reloaded;
			reloaded.SetRGB(original, 0.f, 2.f);
			reloaded.SetHSV(reloaded.hsv, 0.f, 2.f);
			for (size_t i = 0; i < original.size(); ++i)
				Require(Near(original[i], reloaded.rgb[i]), "Valid HDR colours round-trip without clipping to one");
		}
	}
	std::cout << "Editor color state checks passed\n";
	return 0;
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
