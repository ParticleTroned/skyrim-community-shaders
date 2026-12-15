#include "Menu/LiveTimingFeedback.h"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	using Feedback = MenuUI::LiveTimingFeedback;
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	struct Run
	{
		Feedback feedback;
		int ticks = 0;
		std::uint64_t identity = 0;
		double Now() const { return ticks * 0.01; }
		void Tick(std::array<float, 3> values, bool fresh = true)
		{
			++ticks;
			if (fresh)
				++identity;
			feedback.Observe(Now(), { { { values[0], identity }, { values[1], identity }, { values[2], identity } } });
		}
		void Feed(std::array<float, 3> values, int count = 125, bool fresh = true)
		{
			for (int i = 0; i < count; ++i)
				Tick(values, fresh);
		}
		auto Directions() const { return feedback.Directions(Now()); }
	};

	void DirectionAndExpiry()
	{
		Run run;
		run.Feed({ 10, 6, 2 });
		Check(run.Directions() == std::array{ 0, 0, 0, 0 }, "passive scene changes alone must not start highlighting");
		run.feedback.Changed(run.Now());
		run.Feed({ 200, 200, 200 }, 99);
		Check(run.Directions() == std::array{ 0, 0, 0, 0 }, "transition spikes must be excluded during settling");
		run.Feed({ 8, 5, 3 });
		Check(run.Directions() == std::array{ -1, -1, -1, 1 }, "higher FPS and lower frame/GPU time must be green; higher CPU time magenta");
		run.Feed({ 8, 5, 3 }, 510);
		Check(run.Directions() == std::array{ 0, 0, 0, 0 }, "highlight must expire without a timer or worker");
		run.feedback.Changed(run.Now());
		run.Feed({ 10, 6, 2 }, 225);
		Check(run.Directions() == std::array{ 1, 1, 1, -1 }, "lower FPS and higher times must be magenta; CPU improvements green");
	}

	void NoiseAndUnavailable()
	{
		Run small;
		small.Feed({ 10, 6, 2 });
		small.feedback.Changed(small.Now());
		small.Feed({ 10.05f, 6.02f, 2.01f }, 225);
		Check(small.Directions() == std::array{ 0, 0, 0, 0 }, "tiny stable changes must remain neutral even with zero variance");
		Run noisy;
		for (int i = 0; i < 125; ++i)
			noisy.Tick({ (i / 25) % 2 ? 8.0f : 12.0f, 6, 0 });
		noisy.feedback.Changed(noisy.Now());
		noisy.Feed({ 11, 6, 3 }, 225);
		Check(noisy.Directions() == std::array{ 0, 0, 0, 0 }, "noise and missing baseline metrics must not claim a significant change");
		Run duplicate;
		duplicate.Feed({ 10, 6, 2 });
		duplicate.feedback.Changed(duplicate.Now());
		duplicate.Feed({ 8, 5, 1 }, 225, false);
		Check(duplicate.Directions() == std::array{ 0, 0, 0, 0 }, "repeated frame identities cannot create a measurement window");
	}

	void InterruptedAndRapidEdits()
	{
		Run shortBaseline;
		shortBaseline.Feed({ 10, 6, 2 }, 20);
		shortBaseline.feedback.Changed(shortBaseline.Now());
		shortBaseline.Feed({ 8, 5, 1 }, 225);
		Check(shortBaseline.Directions() == std::array{ 0, 0, 0, 0 }, "an incomplete pre-edit baseline must remain neutral");
		Run rapid;
		rapid.Feed({ 10, 6, 2 });
		rapid.feedback.Changed(rapid.Now());
		rapid.feedback.Changed(rapid.Now());
		rapid.Feed({ 8, 5, 1 }, 50);
		rapid.feedback.Changed(rapid.Now());
		rapid.Feed({ 7, 4, 1 }, 225);
		Check(rapid.Directions() == std::array{ -1, -1, -1, -1 }, "rapid or duplicate edit notifications must preserve the stable pre-edit baseline");
		rapid.identity = 0;
		rapid.Tick({ 7, 4, 1 });
		Check(rapid.Directions() == std::array{ 0, 0, 0, 0 }, "sample counter rollback must invalidate the old comparison");
		rapid.ticks += 100;
		Check(rapid.Directions() == std::array{ 0, 0, 0, 0 }, "a hidden interval must not retain a stale highlight");
		rapid.Feed({ 20, 12, 4 });
		Check(rapid.Directions() == std::array{ 0, 0, 0, 0 }, "reopening must begin a fresh baseline without attributing changes to old edits");
		rapid.feedback.Observe(std::numeric_limits<double>::quiet_NaN(), {});
		Check(rapid.Directions() == std::array{ 0, 0, 0, 0 }, "invalid clocks must clear feedback");
	}

	void InterruptedDuringSettling()
	{
		Run stalled;
		stalled.Feed({ 10, 6, 2 });
		stalled.feedback.Changed(stalled.Now());
		stalled.Feed({ 10, 6, 2 }, 75, false);
		stalled.Feed({ 8, 5, 1 }, 150);
		Check(stalled.Directions() == std::array{ 0, 0, 0, 0 }, "a source stalled during settling must lose its pre-edit baseline");

		Run restarted;
		restarted.Feed({ 10, 6, 2 });
		restarted.feedback.Changed(restarted.Now());
		restarted.identity = 50;
		restarted.Feed({ 8, 5, 1 }, 225);
		Check(restarted.Directions() == std::array{ 0, 0, 0, 0 }, "a source restart during settling must be detected even if its identity catches up");
	}
}

int main()
{
	try {
		DirectionAndExpiry();
		NoiseAndUnavailable();
		InterruptedAndRapidEdits();
		InterruptedDuringSettling();
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	std::cout << "Live timing feedback tests passed\n";
}
