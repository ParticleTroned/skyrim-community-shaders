#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

/** Time-based adaptive smoothing for tracked pointer samples. */
template <std::size_t Dimensions>
class WandPointerFilter
{
public:
	using Point = std::array<float, Dimensions>;
	void Reset() { *this = {}; }

	/** Repeated pose timestamps cannot advance smoothing; stalls retain bounded continuity. */
	Point Update(Point input, double seconds, bool hold = false)
	{
		if (!std::isfinite(seconds) || !std::ranges::all_of(input, [](float value) { return std::isfinite(value); })) {
			Reset();
			return input;
		}
		const double elapsed = seconds - sampleSeconds;
		if (!valid || elapsed < 0.0) {
			output = previousInput = input;
			velocity = {};
			sampleSeconds = seconds;
			valid = true;
			return output;
		}
		if (elapsed <= 0.0)
			return output;
		sampleSeconds = seconds;
		const float dt = static_cast<float>(std::min(elapsed, kMaxSmoothingStepSeconds));
		const float velocityAlpha = Alpha(kVelocityCutoffHz, dt);
		float speedSquared = 0.0f;
		for (std::size_t axis = 0; axis < Dimensions; ++axis) {
			const float rawVelocity = static_cast<float>((input[axis] - previousInput[axis]) / elapsed);
			velocity[axis] += velocityAlpha * (rawVelocity - velocity[axis]);
			speedSquared += velocity[axis] * velocity[axis];
		}
		previousInput = input;
		if (hold)
			return output;
		const float cutoff = std::min(kMaxCutoffHz, kRestCutoffHz + kSpeedCoefficient * std::sqrt(speedSquared));
		const float alpha = Alpha(cutoff, dt);
		for (std::size_t axis = 0; axis < Dimensions; ++axis)
			output[axis] += alpha * (input[axis] - output[axis]);
		return output;
	}

private:
	static constexpr double kMaxSmoothingStepSeconds = 0.05;
	static constexpr float kRestCutoffHz = 4.0f;
	static constexpr float kMaxCutoffHz = 30.0f;
	static constexpr float kVelocityCutoffHz = 5.0f;
	static constexpr float kSpeedCoefficient = 10.0f;
	static float Alpha(float cutoffHz, float dt)
	{
		return -std::expm1(-2.0f * std::numbers::pi_v<float> * cutoffHz * dt);
	}
	Point output{}, previousInput{}, velocity{};
	double sampleSeconds = 0.0;
	bool valid = false;
};
