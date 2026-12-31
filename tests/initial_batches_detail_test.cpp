#include "Diagnostics/InitialBatchesDetailJson.h"
#include "Diagnostics/InitialBatchesDetailRuntime.h"
#include <iostream>
#include <stdexcept>
#include <thread>

namespace D = CSX::ProfilerRecording::InitialBatchesDetail;
namespace W = CSX::ProfilerRecording::WorldDetail;
void TestInitialBatchShaders();
namespace
{
	int64_t now = 1;
	unsigned clocks = 0;
	int64_t Clock() noexcept
	{
		++clocks;
		return now;
	}
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	void Policy()
	{
		W::Start(false);
		Check(!D::Active() && !D::Buffer::Begin(1), "disabled capture admitted work");
		Check(D::Measure<false>(nullptr, D::Stage::BatchStep, [] { return 42; }) == 42 && clocks == 0, "normal path changed return or read a clock");
		W::Start(true);
		Check(!D::Buffer::Begin(1), "capture admitted before owner binding");
		W::BindOwner();
		auto capture = D::Buffer::Begin(1);
		capture->clock = Clock;
		capture->start = 1;
		capture->frequency = 1000;
		capture->batchHookAvailable = true;
		{
			D::Activation active(capture.get());
			Check(D::Active() == capture.get(), "capture not active");
			bool foreign = true;
			const auto skips = W::skippedScopes.load();
			std::thread worker([&] { foreign = D::Active() != nullptr; });
			worker.join();
			Check(!foreign && W::skippedScopes.load() == skips, "foreign thread touched metadata or inflated skipped GPU scopes");
			{
				D::Capture nested;
				D::Activation other(&nested);
				Check(D::Active() == &nested, "nested capture not isolated");
			}
			Check(D::Active() == capture.get(), "nested capture did not restore owner");
			now = 10;
			const auto result = D::Measure<true>(capture.get(), D::Stage::BatchStep, [&] {
				now = 20;
				D::Measure<true>(capture.get(), D::Stage::StateLookup, [&] { now = 30; });
				now = 40;
				D::Measure<true>(capture.get(), D::Stage::NativeBatch, [&] { now = 240; });
				now = 260;
				return false; }, 123, 7);
			Check(!result && capture->scope == nullptr, "batch changed return or leaked nesting");
			Check(capture->stages[0].inclusiveTicks == 250 && capture->stages[0].selfTicks == 40 && capture->observedTicks == 250, "nested wall time was double counted");
			Check(capture->longest[0].technique == 123 && capture->longest[0].bucket == 7, "lost batch identity");
		}
		Check(!D::Active(), "finished root retained active pointer");
		capture->end = 299;
		capture->completed = capture->finished = capture->collectionComplete = true;
		const auto frame = D::Take(1);
		const auto saved = D::ToJson(frame, 1)["captures"][0];
		Check(saved["elapsedMs"] == 298 && saved["unattributedMs"] == 48 && saved["stages"][2]["inclusiveMs"] == 200, "invalid aggregate serialization");
		capture->stages[2].invalidIntervals = 1;
		const auto invalidChild = D::ToJson(frame, 1)["captures"][0];
		Check(invalidChild["elapsedMs"] == 298 && invalidChild["unattributedMs"].is_null() && invalidChild["stages"][2]["inclusiveMs"].is_null(), "invalid child erased root timing or invented a complete breakdown");
		capture->stages[2].invalidIntervals = 0;
		capture->collectionComplete = false;
		Check(D::ToJson(frame, 1)["captures"][0]["unattributedMs"].is_null(), "interrupted collection attributed missing samples to engine work");
		capture->collectionComplete = true;
		Check(D::Take(1).count == 0 && D::ToJson(frame, 2)["captures"].empty(), "capture transferred twice or crossed frame identity");
		capture->batchHookAvailable = false;
		const auto unavailable = D::ToJson(frame, 1)["captures"][0]["stages"][0];
		Check(unavailable["inclusiveMs"].is_null() && unavailable["calls"].is_null(), "missing hook reported zero cost or zero observed calls");
		capture->completed = false;
		Check(D::ToJson(frame, 1)["captures"][0]["elapsedMs"].is_null(), "incomplete call reported completed timing");
		for (size_t i = 0; i < D::kMaximumCaptures + 2; ++i)
			if (auto complete = D::Buffer::Begin(2))
				complete->finished = true;
		const auto bounded = D::Take(2);
		Check(bounded.count == D::kMaximumCaptures && bounded.omitted == 2, "root bound lost overflow evidence");
		D::Buffer::Begin(3);
		W::Start(true);
		W::BindOwner();
		Check(D::Take(3).count == 0, "stale session capture survived restart");
		{
			D::Activation active(capture.get());
			W::Start(true);
			W::BindOwner();
			Check(!D::Active(), "old active scope leaked into a new recording");
		}
		W::Start(false);
	}
	void RootLifecycle()
	{
		W::Start(true);
		W::BindOwner();
		{
			D::RootScope root(10, 1, 20, 3, -1);
			Check(D::Active() && D::Active()->clock && D::Active()->cpuStart.requested, "published an uninitialized root");
			Check(D::Active()->batchHookAvailable, "VR capture lost the installed batch hook");
			{
				D::RootScope nested(10, 2, 20, 3, -1);
			}
			const auto unfinished = D::Take(10);
			Check(unfinished.count == 1 && unfinished.captures[0]->ordinal == 1 && unfinished.unfinishedCaptures == 1, "writer received mutable in-flight capture or lost a finished peer");
		}
		Check(!D::Active(), "root did not restore inactive state");
		{
			D::RootScope root(11, 1, 20, 3, -1);
			W::enabled.store(false);
		}
		W::enabled.store(true);
		const auto stopped = D::Take(11);
		Check(stopped.count == 1 && stopped.captures[0]->finished && stopped.captures[0]->completed && !stopped.captures[0]->collectionComplete, "stop during engine call claimed complete collection");
		for (size_t i = 0; i < D::kMaximumCaptures; ++i) {
			D::RootScope root(12, 1, 20, 3, -1);
		}
		D::Capture parent;
		{
			D::Activation parentScope(&parent);
			{
				D::RootScope omitted(12, 1, 20, 3, -1);
				Check(!D::Active(), "omitted nested root leaked observations to its parent");
			}
			Check(D::Active() == &parent, "omitted root did not restore its parent");
		}
		const auto bounded = D::Take(12);
		Check(bounded.count == D::kMaximumCaptures && bounded.omitted == 1, "root overflow lost availability");
		try {
			D::RootScope unwinding(13, 1, 20, 3, -1);
			throw std::runtime_error("engine failed");
		} catch (const std::runtime_error&) {}
		const auto unwound = D::Take(13);
		Check(!D::Active() && unwound.count == 1 && unwound.captures[0]->finished && !unwound.captures[0]->completed, "unwinding root leaked activation or claimed successful completion");
		W::Start(false);
	}
	void BoundedAndUnwinding()
	{
		D::Capture capture;
		capture.clock = Clock;
		for (uint32_t i = 1; i <= 100; ++i) {
			now = 1000;
			D::Measure<true>(&capture, D::Stage::BatchStep, [&] { now += i; }, i);
		}
		Check(capture.stages[0].calls == 100 && capture.stages[0].longestTicks == 100 && capture.longestCount == D::kMaximumLongestBatches, "bounded samples lost aggregate work");
		for (const auto& span : capture.longest) Check(span.technique >= 93, "longest batches retained shorter work");
		for (uint32_t i = 0; i < 100; ++i) {
			now = 2000;
			D::Measure<true>(&capture, D::Stage::BatchStep, [&] { ++now; }, 0);
		}
		now = 3000;
		D::Measure<true>(&capture, D::Stage::BatchStep, [&] { now += 101; }, 101);
		for (const auto& span : capture.longest) Check(span.technique >= 94, "cached minimum missed a later expensive batch");
		try {
			D::Measure<true>(&capture, D::Stage::BatchStep, [&] { ++now; throw std::runtime_error("engine exception"); });
		} catch (const std::runtime_error&) {}
		Check(capture.scope == nullptr, "exception leaked diagnostic stack");
		now = 100;
		D::Measure<true>(&capture, D::Stage::NativeBatch, [&] { now = 99; });
		Check(capture.stages[2].invalidIntervals == 1, "clock regression reported valid time");
	}
}
int main()
{
	try {
		Policy();
		BoundedAndUnwinding();
		RootLifecycle();
		TestInitialBatchShaders();
		std::cout << "Initial batch gating, nesting, bounds and correlation passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
