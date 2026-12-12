#pragma once

#include "Diagnostics/EngineUpdateSampler.h"
#include <cmath>
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording
{
	inline constexpr const char* kEngineCpuAccountingCoverage = "Optional detailed-mode GetThreadTimes user/kernel deltas and QueryThreadCycleTime cycles for the main-update thread only. Accounting reads sit inside the elapsed interval and add overhead. GetThreadTimes may be coarse for a short update. Off-CPU is a wall-minus-accounted-CPU estimate, including blocking, preemption, descheduling and accounting error, not a measured wait reason. Zero CPU accounting with positive cycles, regressed counters and CPU exceeding wall time suppress the estimate. Raw cycles are not milliseconds. Other threads are excluded.";
	/** Preserve raw accounting and errors without inventing precise waits from coarse CPU counters. */
	inline nlohmann::json EngineCpuAccountingJson(const EngineUpdateSample& sample, int64_t frequency)
	{
		using Json = nlohmann::json;
		const auto& a = sample.cpuStart;
		const auto& b = sample.cpuEnd;
		Json result{ { "state", "disabled" }, { "userCpuMs", nullptr }, { "kernelCpuMs", nullptr }, { "accountedCpuMs", nullptr },
			{ "executionCycles", nullptr }, { "offCpuEstimateMs", nullptr }, { "offCpuEstimateReason", "detailed_recording_disabled" } };
		if (!a.requested && !b.requested)
			return result;
		const bool times = a.requested && b.requested && a.timesValid && b.timesValid;
		const bool cycles = a.requested && b.requested && a.cyclesValid && b.cyclesValid;
		const bool monotonicTimes = times && b.user100ns >= a.user100ns && b.kernel100ns >= a.kernel100ns;
		const bool monotonicCycles = cycles && b.cycles >= a.cycles;
		result["state"] = monotonicTimes ? "available" : "unavailable";
		result["timesReason"] = monotonicTimes ? "available" : (times ? "counter_regressed" : "read_failed_or_missing");
		result["cyclesReason"] = monotonicCycles ? "available" : (cycles ? "counter_regressed" : "read_failed_or_missing");
		result["readErrors"] = { { "startTimes", a.timesError }, { "endTimes", b.timesError }, { "startCycles", a.cyclesError }, { "endCycles", b.cyclesError } };
		if (monotonicCycles)
			result["executionCycles"] = b.cycles - a.cycles;
		result["offCpuEstimateReason"] = "cpu_accounting_unavailable";
		if (!monotonicTimes)
			return result;
		const double user = static_cast<double>(b.user100ns - a.user100ns) / 10000.0;
		const double kernel = static_cast<double>(b.kernel100ns - a.kernel100ns) / 10000.0;
		const double cpu = user + kernel;
		result["userCpuMs"] = user;
		result["kernelCpuMs"] = kernel;
		result["accountedCpuMs"] = cpu;
		const double elapsed = frequency > 0 && sample.end > sample.start ? static_cast<double>(sample.end - sample.start) * 1000.0 / static_cast<double>(frequency) : 0;
		if (elapsed <= 0 || !std::isfinite(elapsed))
			result["offCpuEstimateReason"] = "elapsed_unavailable";
		else if (cpu > elapsed)
			result["offCpuEstimateReason"] = "cpu_exceeds_elapsed";
		else if (!monotonicCycles)
			result["offCpuEstimateReason"] = "cycles_unavailable";
		else if (cpu == 0 && b.cycles > a.cycles)
			result["offCpuEstimateReason"] = "cpu_accounting_below_resolution";
		else {
			result["offCpuEstimateMs"] = elapsed - cpu;
			result["offCpuEstimateReason"] = "coarse_estimate_not_wait_cause";
		}
		return result;
	}
}
