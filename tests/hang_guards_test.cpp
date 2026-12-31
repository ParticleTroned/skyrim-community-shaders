#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace Util::Units
{
#include "angle_wrap_under_test.h"
}

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void TestAngles()
	{
		struct Case
		{
			float input;
			float unsignedResult;
			float signedResult;
		};
		constexpr Case cases[] = {
			{ 0, 0, 0 }, { 1, 1, 1 }, { -1, 359, -1 }, { 180, 180, 180 }, { -180, 180, -180 },
			{ 181, 181, -179 }, { -181, 179, 179 }, { 360, 0, 0 }, { -360, 0, 0 },
			{ 720, 0, 0 }, { -720, 0, 0 }, { 100000, 280, -80 }, { -100000, 80, 80 },
			{ -1e-9f, 0, -1e-9f }
		};
		for (const auto& value : cases) {
			Require(Util::Units::NormalizeDegrees0To360(value.input) == value.unsignedResult, "unsigned angle mismatch");
			Require(Util::Units::NormalizeDegreesToSignedRange(value.input) == value.signedResult, "signed angle mismatch");
		}
		for (float value : { 1e10f, -1e10f, std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() }) {
			const auto unsignedResult = Util::Units::NormalizeDegrees0To360(value);
			const auto signedResult = Util::Units::NormalizeDegreesToSignedRange(value);
			Require(std::isfinite(unsignedResult) && unsignedResult >= 0 && unsignedResult < 360, "large unsigned angle out of range");
			Require(std::isfinite(signedResult) && signedResult >= -180 && signedResult <= 180, "large signed angle out of range");
		}
		for (float value : { std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			Require(Util::Units::NormalizeDegrees0To360(value) == 0, "nonfinite unsigned angle");
			Require(Util::Units::NormalizeDegreesToSignedRange(value) == 0, "nonfinite signed angle");
		}
	}

}

int main()
{
	try {
		TestAngles();
		std::cout << "Hang guard tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
