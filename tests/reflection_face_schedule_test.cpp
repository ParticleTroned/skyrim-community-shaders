#include "../src/Features/DynamicCubemaps/ReflectionFaceSchedule.h"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

int main()
try {
	using Draw = ReflectionFaceSchedule::Draw;
	ReflectionFaceSchedule schedule;
	std::vector<Draw> output;
	const auto render = [&](Draw draw) { output.push_back(draw); };
	for (int update = 0; update < 12; ++update) {
		schedule.Submit({ 1, true, false, false }, render);
		schedule.Submit({ 2, true, true, false }, render);
		schedule.Finish(render);
	}
	constexpr std::array expected{ 32, 1, 2, 16, 4, 8 };
	Require(output.size() == 12, "two native draws must produce exactly one completed draw per update");
	for (std::size_t i = 0; i < output.size(); ++i)
		Require(output[i].faceMask == expected[i % 6] && output[i].clearScenes && output[i].silhouettes && !output[i].extra,
			"rotation must cover every face and preserve the terminating draw's flags");

	for (const int mask : { 0, 3, 63, 64, -1 }) {
		schedule = {};
		output.clear();
		schedule.Submit({ mask, false, true, true }, render);
		schedule.Finish(render);
		Require(output.size() == 1 && output[0].faceMask == mask && !output[0].silhouettes && output[0].extra,
			"nonstandard and full-cube masks must pass through unchanged");
	}

	schedule = {};
	output.clear();
	schedule.Submit({ 4, false, false, true }, render);
	schedule.Submit({ 8, true, false, false }, render);
	schedule.Submit({ 16, false, true, true }, render);
	schedule.Finish(render);
	Require(output.size() == 3 && output[0].faceMask == 4 && output[1].faceMask == 8 && output[2].faceMask == 16,
		"a three-call batch must preserve every original draw in order");
	Require(!output[0].clearScenes && !output[1].clearScenes && output[2].clearScenes,
		"an unrecognized batch must preserve engine scene ownership");

	schedule = {};
	output.clear();
	schedule.Submit({ 4, false, false, true }, render);
	schedule.Finish(render);
	Require(output.size() == 1 && output[0].faceMask == 4 && !output[0].clearScenes,
		"an incomplete batch must flush its held draw without inventing a clear");
	schedule.Finish(render);
	Require(output.size() == 1, "finishing twice must not replay a held draw");
	schedule = {};
	schedule.Submit({ 1, false, false, true }, render);
	schedule.Submit({ 2, false, true, true }, render);
	schedule.Finish(render);
	Require(output.size() == 2 && output.back().faceMask == 32, "invalidation must restart the next rotation at the ground");
	std::cout << "Reflection face scheduling boundary cases passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
