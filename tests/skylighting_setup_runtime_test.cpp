#include "Diagnostics/SkylightingSetupDetail.h"
#include <Windows.h>
#include <functional>
#include <memory>
#include <stdexcept>
#include <thread>

namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F function;
		~scope_exit() { function(); }
	};
}
namespace RE
{
	struct Precipitation
	{
		struct
		{
			void* cullingProcess = this;
			std::shared_ptr<int> accumulator = std::make_shared<int>(0);
		} occlusionData;
		unsigned calls = 0;
		std::function<void()> operation = [] {};
		void SetupMask()
		{
			++calls;
			operation();
		}
	};
}
namespace CSX::ProfilerRecording::SkylightingSetupDetail
{
	std::atomic_flag observerBusy = ATOMIC_FLAG_INIT;
	unsigned clocks = 0, installs = 0, restores = 0;
	int64_t ReadClock() noexcept { return ++clocks; }
	struct Hooks
	{
		Hooks(Capture&, const Context&) { ++installs; }
		~Hooks() { ++restores; }
	};
}
namespace CSX::ProfilerRecording::SkylightingDetail
{
	struct Capture
	{
		SkylightingSetupDetail::Capture setupCpu;
	};
	enum Stage
	{
		MaskSetup
	};
	template <Stage, bool, class F>
	void Run(const std::shared_ptr<Capture>&, F function)
	{
		function();
	}
#include "skylighting_setup_runtime_under_test.h"
}

void TestSkylightingSetupRuntime()
{
	namespace D = CSX::ProfilerRecording::SkylightingDetail;
	namespace S = CSX::ProfilerRecording::SkylightingSetupDetail;
	namespace W = CSX::ProfilerRecording::WorldDetail;
	const auto check = [](bool passed, const char* message) { if (!passed) throw std::runtime_error(message); };
	const auto begin = [] {
		auto capture = std::make_shared<D::Capture>();
		capture->setupCpu.generation = W::generation.load();
		return capture;
	};
	W::Start(false);
	RE::Precipitation precipitation;
	auto disabled = begin();
	D::RunMaskSetup(disabled, &precipitation);
	check(precipitation.calls == 1 && !S::clocks && !S::installs, "disabled setup performed diagnostic work or lost operation");
	W::Start(true);
	W::BindOwner();
	D::RunMaskSetup(disabled, &precipitation);
	check(precipitation.calls == 2 && !S::clocks && !S::installs, "new recording adopted an expired setup capture");
	D::RunMaskSetup({}, &precipitation);
	check(precipitation.calls == 3 && !S::installs, "allocation failure installed observers");
	auto capture = begin();
	std::thread foreign([&] { D::RunMaskSetup(capture, &precipitation); });
	foreign.join();
	check(precipitation.calls == 4 && !S::installs, "foreign thread installed observers");
	auto nested = begin();
	RE::Precipitation inner;
	precipitation.operation = [&] {
		check(S::Active() && S::Active()->accumulator == precipitation.occlusionData.accumulator.get(), "setup lost owner identity");
		D::RunMaskSetup(nested, &inner);
		check(S::Active() && S::Active()->capture.generation == capture->setupCpu.generation, "nested call did not restore owner context");
	};
	D::RunMaskSetup(capture, &precipitation);
	check(S::installs == 1 && S::restores == 1 && !S::active && !S::observerBusy.test(), "nested setup leaked observers or ownership");
	check(nested->setupCpu.hooks[0].installError == ERROR_BUSY && !nested->setupCpu.collectionComplete, "nested setup claimed complete child evidence");
	check(capture->setupCpu.finished && capture->setupCpu.completed && capture->setupCpu.collectionComplete, "successful setup did not complete");
	auto failed = begin();
	precipitation.operation = [] { throw std::runtime_error("engine"); };
	bool threw = false;
	try {
		D::RunMaskSetup(failed, &precipitation);
	} catch (const std::runtime_error&) {
		threw = true;
	}
	check(threw && failed->setupCpu.finished && !failed->setupCpu.completed && !S::active && !S::observerBusy.test() && S::restores == 2, "exception was swallowed or leaked observer state");
	auto stopped = begin();
	precipitation.operation = [] { W::Start(false); };
	D::RunMaskSetup(stopped, &precipitation);
	check(stopped->setupCpu.finished && !stopped->setupCpu.collectionComplete && S::restores == 3, "stop left a complete capture or active hooks");
	const auto clocks = S::clocks, installs = S::installs;
	D::RunMaskSetup(stopped, &precipitation);
	check(clocks == S::clocks && installs == S::installs, "stopped recording restarted detailed setup");
}
