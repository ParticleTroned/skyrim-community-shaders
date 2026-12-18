#pragma once

#include "Utils/SystemMemory.h"

#include <cstdint>
#include <optional>

namespace StartupMemoryPolicy
{
	inline constexpr std::uint64_t MiB = 1024ull * 1024ull;
	inline constexpr std::uint64_t GiB = 1024ull * MiB;
	inline constexpr std::uint64_t AdviceStepMiB = 500;

	enum class Phase
	{
		Unchecked,
		Sufficient,
		Unavailable,
		AwaitingDecision,
		Accepted,
		Exiting
	};

	/** Suggested growth of the current allocation, with room for Windows overhead. */
	struct PagefileAdvice
	{
		std::uint64_t additionalMiB = 0;
		std::optional<std::uint64_t> totalInitialMiB;
	};

	inline PagefileAdvice MakeAdvice(const Util::SystemMemorySample& a_memory, const Util::SystemPagefileSample& a_pagefiles)
	{
		if (!a_memory.valid || a_memory.commitLimitBytes == 0 || a_memory.commitLimitBytes >= Util::RecommendedSystemCommitBytes)
			return {};
		const auto shortfall = Util::RecommendedSystemCommitBytes - a_memory.commitLimitBytes;
		// Round growth up to whole GiB and leave one GiB beyond the recommendation.
		PagefileAdvice advice{ .additionalMiB = ((shortfall + GiB - 1) / GiB + 1) * (GiB / MiB) };
		if (a_pagefiles.valid && a_pagefiles.allocatedBytes <= a_memory.commitLimitBytes)
			advice.totalInitialMiB = ((a_pagefiles.allocatedBytes + GiB - 1) / GiB) * (GiB / MiB) + advice.additionalMiB;
		const auto roundForEntry = [](std::uint64_t a_sizeMiB) {
			return ((a_sizeMiB + AdviceStepMiB - 1) / AdviceStepMiB) * AdviceStepMiB;
		};
		advice.additionalMiB = roundForEntry(advice.additionalMiB);
		if (advice.totalInitialMiB)
			advice.totalInitialMiB = roundForEntry(*advice.totalInitialMiB);
		return advice;
	}

	/** One startup decision per process; save loads and later memory samples cannot rearm it. */
	class Session
	{
	public:
		void Initialize(const Util::SystemMemorySample& a_memory, const Util::SystemPagefileSample& a_pagefiles)
		{
			if (phase != Phase::Unchecked)
				return;
			memory = a_memory;
			pagefiles = a_pagefiles;
			advice = MakeAdvice(memory, pagefiles);
			phase = !memory.valid || memory.commitLimitBytes == 0                 ? Phase::Unavailable :
			        memory.commitLimitBytes >= Util::RecommendedSystemCommitBytes ? Phase::Sufficient :
			                                                                        Phase::AwaitingDecision;
		}

		bool SetAcknowledged(bool a_acknowledged)
		{
			if (phase != Phase::AwaitingDecision)
				return false;
			acknowledged = a_acknowledged;
			return true;
		}

		bool Continue()
		{
			if (phase != Phase::AwaitingDecision || !acknowledged)
				return false;
			phase = Phase::Accepted;
			return true;
		}

		bool Exit()
		{
			if (phase != Phase::AwaitingDecision)
				return false;
			phase = Phase::Exiting;
			return true;
		}

		bool IsBlocking() const { return phase == Phase::AwaitingDecision || phase == Phase::Exiting; }
		Phase phase = Phase::Unchecked;
		bool acknowledged = false;
		Util::SystemMemorySample memory;
		Util::SystemPagefileSample pagefiles;
		PagefileAdvice advice;
	};
}
