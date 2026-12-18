#include "Menu/StartupMemoryPolicy.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	using namespace StartupMemoryPolicy;

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	Util::SystemMemorySample Memory(std::uint64_t a_capacity)
	{
		return { .valid = true, .commitUsedBytes = 20 * GiB, .commitLimitBytes = a_capacity, .physicalTotalBytes = 32 * GiB, .physicalAvailableBytes = 16 * GiB };
	}

	void CheckStartupDecisions()
	{
		for (const auto capacity : { 1ull, 32 * GiB, 64 * GiB, Util::RecommendedSystemCommitBytes - 1 }) {
			Session session;
			session.Initialize(Memory(capacity), {});
			Require(session.IsBlocking() && !session.acknowledged, "Below recommendation must require an unchecked decision");
			Require(!session.Continue() && session.IsBlocking(), "Continue must reject an unchecked acknowledgement");
			Require(session.SetAcknowledged(true), "Pending warning must accept an explicit checkbox change");
			Require(session.SetAcknowledged(false) && !session.Continue(), "Unchecking must disable Continue again");
			Require(session.SetAcknowledged(true) && session.Continue(), "Acknowledged warning must allow this session");
			Require(session.phase == Phase::Accepted && !session.IsBlocking(), "Accepted warning must release the gate");
			session.Initialize(Memory(8 * GiB), {});
			Require(session.phase == Phase::Accepted && session.memory.commitLimitBytes == capacity, "Later samples and save loads must not rearm the warning");
			Require(!session.Continue() && !session.SetAcknowledged(false) && !session.Exit(), "Completed decisions must reject later mutations");
			Session nextLaunch;
			nextLaunch.Initialize(Memory(capacity), {});
			Require(nextLaunch.IsBlocking() && !nextLaunch.acknowledged, "Acknowledgement must not survive the next launch");
		}
		for (const auto capacity : { Util::RecommendedSystemCommitBytes, 256 * GiB }) {
			Session session;
			auto memory = Memory(capacity);
			memory.commitUsedBytes = capacity;
			memory.physicalAvailableBytes = 0;
			session.Initialize(memory, {});
			Require(session.phase == Phase::Sufficient && !session.IsBlocking(), "Only total capacity matters, including at the exact threshold");
			session.Initialize(Memory(16 * GiB), {});
			Require(!session.IsBlocking(), "Sufficient startup must not become a runtime warning");
		}
		Session unavailable;
		unavailable.Initialize({ .error = 5 }, {});
		Require(unavailable.phase == Phase::Unavailable && !unavailable.IsBlocking(), "Failed query must allow startup");
		unavailable.Initialize(Memory(16 * GiB), {});
		Require(!unavailable.IsBlocking(), "Failed startup check must not retry during gameplay");
		Session zero;
		zero.Initialize(Memory(0), {});
		Require(zero.phase == Phase::Unavailable && !zero.IsBlocking(), "Zero capacity is unavailable, not proof of insufficient memory");
		Session exit;
		exit.Initialize(Memory(64 * GiB), {});
		Require(exit.Exit() && exit.IsBlocking(), "Exit must work without acknowledgement and retain the input gate");
		Require(!exit.SetAcknowledged(true) && !exit.Continue(), "Exit cannot become Continue");
	}

	void CheckPagefileAdvice()
	{
		const auto memory = Memory(64 * GiB);
		const auto screenshot = MakeAdvice(memory, { .valid = true, .allocatedBytes = 3 * GiB });
		Require(screenshot.totalInitialMiB == 70000, "The 69632 MiB recommendation must round up to 70000");
		const auto aligned = MakeAdvice(Memory(4 * GiB), { .valid = true });
		Require(aligned.totalInitialMiB == 128000, "An exact 500 MiB multiple must not round up again");
		const auto single = MakeAdvice(memory, { .valid = true, .count = 1, .allocatedBytes = 32 * GiB });
		Require(single.additionalMiB == 67000 && single.totalInitialMiB == 99500, "Advice must round the shortfall plus margin and total allocation up to 500 MiB steps");
		const auto multiple = MakeAdvice(memory, { .valid = true, .count = 3, .allocatedBytes = 32 * GiB });
		Require(multiple.totalInitialMiB == single.totalInitialMiB, "Multiple paging files must use combined allocation without multiplying the recommendation");
		const auto noPagefile = MakeAdvice(Memory(32 * GiB - 64 * MiB), { .valid = true });
		Require(noPagefile.totalInitialMiB && *noPagefile.totalInitialMiB == 100500, "No paging file must still produce a rounded initial allocation and account for Windows overhead");
		const auto partial = MakeAdvice(Memory(127 * GiB + GiB / 2), { .valid = true, .allocatedBytes = GiB / 2 });
		Require(partial.additionalMiB == 2500 && partial.totalInitialMiB == 3500, "Fractional GiB values must round upwards before rounding advice to 500 MiB steps");
		const auto unknown = MakeAdvice(memory, { .error = 5 });
		Require(unknown.additionalMiB == single.additionalMiB && !unknown.totalInitialMiB, "Failed allocation query must not invent a current or total allocation");
		const auto overflow = MakeAdvice(memory, { .valid = true, .allocatedBytes = std::numeric_limits<std::uint64_t>::max() });
		Require(!overflow.totalInitialMiB, "Invalid allocation must not wrap into a small recommendation");
		const auto inconsistent = MakeAdvice(memory, { .valid = true, .allocatedBytes = 65 * GiB });
		Require(!inconsistent.totalInitialMiB, "An allocation exceeding the sampled commit limit must not produce an unreliable total");
		Require(MakeAdvice(Memory(128 * GiB), {}).additionalMiB == 0, "Sufficient capacity needs no paging-file advice");
		Require(MakeAdvice({}, {}).additionalMiB == 0, "Unknown capacity needs no paging-file advice");
	}
}

int main()
{
	try {
		CheckStartupDecisions();
		CheckPagefileAdvice();
		std::cout << "Startup memory decisions and pagefile guidance passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
