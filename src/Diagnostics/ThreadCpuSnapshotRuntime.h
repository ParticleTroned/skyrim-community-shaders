#pragma once

#include "Diagnostics/ThreadCpuSnapshot.h"
#include <Windows.h>

namespace CSX::ProfilerRecording
{
	/** Read the calling thread only, without allocating a handle or starting a diagnostic worker. */
	inline ThreadCpuSnapshot ReadThreadCpuSnapshot() noexcept
	{
		ThreadCpuSnapshot result;
		result.requested = true;
		FILETIME creation{}, exit{}, kernel{}, user{};
		const auto thread = GetCurrentThread();
		result.timesValid = GetThreadTimes(thread, &creation, &exit, &kernel, &user) != FALSE;
		if (result.timesValid) {
			result.kernel100ns = (uint64_t(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
			result.user100ns = (uint64_t(user.dwHighDateTime) << 32) | user.dwLowDateTime;
		} else {
			result.timesError = GetLastError();
		}
		ULONG64 cycles{};
		result.cyclesValid = QueryThreadCycleTime(thread, &cycles) != FALSE;
		if (result.cyclesValid)
			result.cycles = cycles;
		else
			result.cyclesError = GetLastError();
		return result;
	}
}
