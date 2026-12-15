#include "../tools/diagnostics/ProfilerStackCorrelation.h"
#include <iostream>

void Check(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
int main()
try {
	for (const auto& invalid : { ProfilerStacks::Json(-1), ProfilerStacks::Json(0), ProfilerStacks::Json(1.5), ProfilerStacks::Json(0x100000000ull) }) {
		bool rejected = false;
		try {
			(void)ProfilerStacks::Identity<std::uint32_t>(invalid);
		} catch (const std::runtime_error&) {
			rejected = true;
		}
		Check(rejected, "invalid identity was narrowed");
	}
	Check(ProfilerStacks::Identity<std::uint32_t>(ProfilerStacks::Json(42)) == 42, "valid identity rejected");
	ProfilerStacks::Correlation c;
	c.process = 42;
	c.frequency = 10000;
	c.Add(100, 200, 7);
	c.Add(100, 200, 7);
	c.Add(200, 300, 7);
	Check(c.windows.size() == 2, "duplicate interval retained");
	c.Profile(99, 7, 1);
	c.Profile(100, 8, 1);
	c.Profile(100, 7, 123);
	c.Profile(100, 7, 123);
	c.Profile(200, 7, 456);
	c.Stack(100, 43, 7, { 1, 2 });
	c.Stack(100, 42, 8, { 1, 2 });
	c.Stack(101, 42, 7, { 1, 2 });
	Check(c.Result(c.windows[0])["samplesWithStacks"] == 0, "mismatched stack attributed");
	c.Stack(100, 42, 7, { 123, 456 });
	c.Stack(100, 42, 7, { 123, 456 });
	c.Stack(100, 42, 7, { 999, 888 });
	c.Stack(100, 42, 7, { 777 });
	const auto first = c.Result(c.windows[0]);
	Check(first["sampleCount"] == 1 && first["samplesWithStacks"] == 1, "sample identity or half-open boundary failed");
	Check(first["samples"][0]["stackFragments"].size() == 2 && first["omittedStackFragments"] == 1, "fragment bounds or deduplication failed");
	Check(c.Result(c.windows[1])["sampleCount"] == 1, "boundary sample assigned to wrong update");
	c.Add(1000, 1150, 7);
	for (unsigned i = 0; i < 150; ++i) c.Profile(1000 + i, 7, i);
	Check(c.Result(c.windows[2])["sampleCount"] == 128 && c.Result(c.windows[2])["omittedSamples"] == 22, "sampling bound hidden");
	c.Add(2000, 3000, 7);
	for (unsigned i = 0; i < 1000; ++i) c.Profile(2000 + i, 7, i);
	Check(c.windows[3].samples.size() == 128 && c.windows[3].samples.rbegin()->first >= 2990, "bounded selection lost the end of a long update");
	c.Add(2050, 2080, 7);
	c.Profile(2060, 7, 99);
	Check(c.windows[4].samples.contains(2060), "overlapping interval lost indexed samples");
	c.Add(2055, 2085, 8);
	c.Profile(2060, 8, 100);
	Check(c.windows[5].samples.at(2060).instruction == 100 && c.windows[4].samples.at(2060).instruction == 99, "thread index conflated samples");
	c.SetTraceRange(100, 1000000000, 1000050000, 1000150000);
	Check(c.Result(c.windows[0])["traceTimeRangeCoverage"] == "partial_overlap", "partial trace overlap hidden");
	Check(c.Result(c.windows[2])["traceTimeRangeCoverage"] == "outside_trace_range", "uncovered update reported as sampled");
	c.SetTraceRange(100, 1000000000, 1000000000, 1000200000);
	Check(c.Result(c.windows[0])["traceTimeRangeCoverage"] == "within_trace_range", "complete time overlap lost");
	bool failed = false;
	try {
		c.Add(300, 200, 7);
	} catch (const std::runtime_error&) {
		failed = true;
	}
	Check(failed, "invalid interval admitted");
	std::cout << "Stack correlation tests passed\n";
	return 0;
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
