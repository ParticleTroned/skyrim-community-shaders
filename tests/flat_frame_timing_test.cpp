#include "Profiler.h"
#include "Utils/ResourceName.h"

#include <iostream>
#include <stdexcept>

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...)
	{
		if (!resource || !std::string_view(format).starts_with("Profiler::"))
			throw std::runtime_error("flat query is unnamed");
	}
}

namespace
{
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	struct Fixture
	{
		ID3D11Device device;
		ID3D11DeviceContext context;
		Profiler profiler;
		explicit Fixture(bool flat = true, int failedQuery = -1)
		{
			device.failedQueryIndex = failedQuery;
			profiler.Initialize(&device, &context, flat);
			profiler.SetUserEnabled(true);
		}
		void Present(uint32_t frame, HRESULT result = S_OK, UINT flags = 0, bool supported = true)
		{
			profiler.RequestCapture();
			const bool owned = profiler.BeginFlatPresent(frame, flags, supported);
			profilerTestClock += 20;  // Simulated blocking Present must not enter CPU duration.
			if (owned)
				profiler.CompleteFlatPresent(result);
		}
	};

	struct FlatObserver final : Profiler::FrameObserver
	{
		struct Entry
		{
			Util::FlatFrameTiming::Sample sample;
			uint64_t epoch;
			bool accepted;
		};
		std::vector<Entry> entries;
		bool WantsCapture() const noexcept override { return true; }
		bool Finished() const noexcept override { return false; }
		void Boundary(uint32_t) noexcept override {}
		void Cpu(uint32_t, const std::vector<Profiler::TimerResult>&, bool) noexcept override {}
		void Resolved(uint32_t, const std::vector<Profiler::TimerResult>&, bool, bool) noexcept override {}
		void FlatTiming(const Util::FlatFrameTiming::Sample& sample, uint64_t epoch, bool accepted, bool) noexcept override { entries.push_back({ sample, epoch, accepted }); }
		void Stop(const char*) noexcept override {}
	};

	void ObserverAssociation()
	{
		Fixture f;
		FlatObserver observer;
		Check(f.profiler.SetFrameObserver(&observer), "flat observer admission failed");
		for (uint32_t frame = 0; frame < 20; ++frame) {
			profilerTestClock += 4;
			f.context.clock += 6;
			f.Present(frame);
		}
		bool associated = false;
		for (const auto& entry : observer.entries) {
			if (!entry.accepted || !entry.sample.resolved || !entry.sample.hasGpu)
				continue;
			for (const auto& prior : observer.entries)
				if (prior.accepted && prior.epoch == entry.epoch && prior.sample.frame == entry.sample.frame &&
					prior.sample.presentId == entry.sample.presentId && prior.sample.hasCpu && !prior.sample.resolved)
					associated = true;
		}
		Check(associated, "delayed flat GPU sample lost its original CPU and Present identity");
		f.Present(20, E_FAIL);
		Check(!observer.entries.back().accepted && observer.entries.back().sample.frame == 20, "failed Present was not reported unavailable");
		f.profiler.SetFrameObserver(nullptr);
	}

	void RuntimeIsolation()
	{
		Fixture vr(false);
		Check(!vr.profiler.GetFlatTiming(), "VR allocated flat state");
		Check(vr.device.queryCreations == static_cast<int>(Profiler::kFrameLatency * (1 + 2 * Profiler::kInitialTimers)), "VR query allocation changed");
		const auto clock = profilerTestClock;
		vr.profiler.BeginFlatPresent(1, 0);
		vr.profiler.CompleteFlatPresent(S_OK);
		Check(vr.context.writes == 0 && vr.context.reads == 0 && profilerTestClock == clock, "flat calls touched VR");
		for (uint32_t frame = 0; frame < 12; ++frame) {
			vr.profiler.RequestCapture();
			vr.profiler.EndFrame(frame);
			Check(vr.profiler.BeginPass("VR::Pass", false), "VR pass capture refused");
			vr.profiler.EndPass(false);
			const auto beforeReads = vr.context.reads;
			const auto beforeWrites = vr.context.writes;
			const auto beforeClock = profilerTestClock;
			vr.profiler.BeginFlatPresent(frame, 0, false);
			vr.profiler.CompleteFlatPresent(E_FAIL);
			Check(vr.context.reads == beforeReads && vr.context.writes == beforeWrites && profilerTestClock == beforeClock,
				"flat path touched an active VR capture");
		}
		vr.profiler.EndFrame(12);
		Check(vr.profiler.GetResults().size() == 1 && vr.profiler.GetResults().front().gpuTimeMs == 1.0f,
			"VR pass timing changed");
	}

	void WholeFrameBoundaries()
	{
		Fixture f;
		f.Present(0);
		for (uint32_t frame = 1; frame <= 20; ++frame) {
			profilerTestClock += 4;
			f.context.clock += 6;
			f.Present(frame);
		}
		bool found = false;
		for (const auto& sample : f.profiler.GetFlatTiming()->samples) {
			if (!sample.hasGpu)
				continue;
			found = true;
			Check(sample.presentId == sample.frame + 1, "GPU lost original frame identity");
			Check(sample.hasCpu && sample.cpuMs == 5.0f, "CPU includes Present wait or uses a different frame");
			Check(sample.gpuMs == 7.0f, "GPU timestamps do not enclose full frame");
		}
		Check(found, "no whole-frame GPU results without named pass scopes");
		const auto id = f.profiler.GetFlatTiming()->presentId;
		const auto writes = f.context.writes;
		f.Present(21, S_OK, DXGI_PRESENT_TEST);
		Check(f.profiler.GetFlatTiming()->presentId == id && f.context.writes == writes, "test Present rotated flat frame");
		const auto epoch = f.profiler.GetFlatTiming()->epoch;
		f.Present(21, DXGI_STATUS_OCCLUDED);
		Check(f.profiler.GetFlatTiming()->samples.empty() && f.profiler.GetFlatTiming()->epoch > epoch, "occluded Present published timing");
		f.Present(22, E_FAIL);
		Check(f.profiler.GetFlatTiming()->samples.empty(), "failed Present published timing");
		f.Present(23, S_FALSE);
		Check(f.profiler.GetFlatTiming()->samples.empty(), "non-presenting status published timing");
		Check(f.profiler.BeginFlatPresent(24, 0), "outer Present did not acquire timing");
		Check(!f.profiler.BeginFlatPresent(25, 0), "nested Present stole timing completion");
		f.profiler.CompleteFlatPresent(S_OK);
		Check(f.profiler.GetFlatTiming()->samples.back().frame == 24, "nested Present changed the source frame");
	}

	void PendingAndFailure()
	{
		for (const bool disjoint : { false, true }) {
			Fixture f;
			f.context.pending = true;
			for (uint32_t frame = 0; frame < 20; ++frame)
				f.Present(frame);
			Check(f.context.reads < 60, "pending GPU caused polling loop");
			Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu; }), "pending GPU lost CPU");
			f.context.pending = false;
			f.context.disjoint = disjoint;
			for (uint32_t frame = 20; frame < 40; ++frame)
				f.Present(frame);
			Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasGpu; }) != disjoint, "disjoint GPU published a valid sample");
			const auto epoch = f.profiler.GetFlatTiming()->epoch;
			f.profiler.Initialize(&f.device, &f.context, true);
			Check(f.profiler.GetFlatTiming()->epoch > epoch && f.profiler.GetFlatTiming()->samples.empty(), "device reset reused timing identity");
			f.Present(40);
		}
		const int flatQueryStart = Profiler::kFrameLatency * (1 + 2 * Profiler::kInitialTimers);
		for (const int failedQuery : { 0, 1, 2, flatQueryStart, flatQueryStart + 1 }) {
			Fixture f(true, failedQuery);
			for (uint32_t frame = 0; frame < 20; ++frame)
				f.Present(frame);
			Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu && !s.hasGpu; }), "missing GPU query prevented CPU fallback");
		}
	}

	void LateReadinessWaitsForNextPresent()
	{
		Fixture f;
		f.context.pending = true;
		for (uint32_t frame = 0; frame <= Profiler::kFrameLatency; ++frame)
			f.Present(frame);
		const auto reads = f.context.reads;
		const auto writes = f.context.writes;
		f.context.pending = false;
		Check(f.profiler.BeginPass("Flat::Late", false), "refused flat frame lost CPU fallback");
		f.profiler.EndPass(false);
		Check(f.context.reads == reads && f.context.writes == writes, "named pass reopened a frame refused at Present");
		for (uint32_t frame = 4; frame < 12; ++frame)
			f.Present(frame);
		bool skipped = false;
		bool recovered = false;
		for (const auto& sample : f.profiler.GetFlatTiming()->samples) {
			if (sample.frame == 4)
				skipped = sample.hasCpu && sample.resolved && !sample.hasGpu;
			if (sample.frame == 5)
				recovered = sample.hasCpu && sample.resolved && sample.hasGpu;
		}
		Check(skipped && recovered, "flat timing did not skip the refused frame and recover at the next Present");
		Check(f.profiler.GetResults().empty(), "late flat pass entered paired GPU history");
	}

	void SharedPassRingAndUnsupportedPath()
	{
		Fixture f;
		f.Present(0);
		for (uint32_t frame = 1; frame < 12; ++frame) {
			Check(f.profiler.BeginPass("Flat::Pass", false), "flat pass capture refused");
			f.context.clock += 2;
			f.profiler.EndPass(false);
			f.Present(frame);
		}
		Check(f.profiler.GetResults().size() == 1 && f.profiler.GetResolvedTotalTimeMs() == 3.0f,
			"whole-frame timing contaminated named pass totals");
		Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasGpu && s.gpuMs == 5; }),
			"whole-frame queries did not share the named pass interval");
		const auto oldEpoch = f.profiler.GetFlatTiming()->epoch;
		for (uint32_t frame = 12; frame < 20; ++frame) {
			f.Present(frame, S_OK, 0, false);
			Check(f.profiler.GetFlatTiming()->samples.empty(), "unsupported presentation path retained timing");
		}
		Check(f.profiler.GetFlatTiming()->epoch > oldEpoch, "unsupported source did not invalidate pending measurements");
		for (uint32_t frame = 20; frame < 32; ++frame)
			f.Present(frame);
		for (const auto& sample : f.profiler.GetFlatTiming()->samples)
			Check(sample.frame >= 20, "unsupported source was republished after returning to D3D11");
		Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu && s.hasGpu; }),
			"timing did not recover after an unsupported presentation path");
		f.profiler.ClearTimers();
		f.context.failed = true;
		for (uint32_t frame = 32; frame < 44; ++frame)
			f.Present(frame);
		Check(std::ranges::none_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasGpu; }),
			"failed query reads published GPU timing");
		Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu; }),
			"failed query reads discarded independent CPU timing");
	}

	void ResetAndDisable()
	{
		Fixture f;
		f.Present(0);
		f.profiler.ClearTimers();
		f.Present(1);
		Check(f.profiler.GetFlatTiming()->samples.size() == 1 &&
				  !f.profiler.GetFlatTiming()->samples.back().hasCpu && f.profiler.GetFlatTiming()->samples.back().resolved,
			"history reset republished a partial frame");
		f.profiler.SetUserEnabled(false);
		const auto disabledClock = profilerTestClock;
		const auto disabledReads = f.context.reads;
		f.context.pending = true;
		for (uint32_t frame = 2; frame < 102; ++frame) {
			f.profiler.BeginFlatPresent(frame, 0);
			f.profiler.CompleteFlatPresent(S_OK);
		}
		Check(profilerTestClock == disabledClock, "disabled flat profiler read the clock");
		Check(f.context.reads == disabledReads && !f.context.activeDisjointQueries,
			"disabled flat profiler polled pending GPU queries or left its frame open");
		Check(f.profiler.GetFlatTiming()->samples.empty(), "disabled profiler republished timing");
		f.context.pending = false;
		f.profiler.SetUserEnabled(true);
		for (uint32_t frame = 102; frame < 111; ++frame)
			f.Present(frame);
		Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu && s.hasGpu; }),
			"profiler did not resume after disable");
		f.profiler.BeginFlatPresent(111, 0);
		f.profiler.ClearTimers();
		f.profiler.CompleteFlatPresent(S_OK);
		Check(f.profiler.GetFlatTiming()->samples.empty(), "Present republished a sample invalidated while pending");
		f.profiler.Release();
		Check(f.context.activeDisjointQueries == 0, "release left a whole-frame disjoint interval open");
	}

	void LiveCountersWithoutPassCapture()
	{
		for (const bool preference : { false, true }) {
			Fixture f;
			f.profiler.SetUserEnabled(preference);
			const auto present = [&](uint32_t frame, bool visible = true, bool supported = true) {
				if (visible)
					f.profiler.RequestFlatTiming();
				profilerTestClock += 4;
				f.context.clock += 6;
				Check(f.profiler.BeginFlatPresent(frame, 0, supported), "live Present was not acquired");
				profilerTestClock += 20;
				f.profiler.CompleteFlatPresent(S_OK);
			};
			for (uint32_t frame = 0; frame < 20; ++frame) {
				present(frame);
				Check(f.profiler.IsUserEnabled() == preference && !f.profiler.IsEnabled() && !f.profiler.GetGpuCaptureEpoch(),
					"live counters enabled pass or external GPU capture");
				Check(!f.profiler.BeginPass("Flat::Hidden", false) && !f.profiler.BeginCpuPass("Flat::Hidden"),
					"live counters admitted pass profiling");
			}
			bool measured = false;
			for (const auto& sample : f.profiler.GetFlatTiming()->samples) {
				if (!sample.hasGpu)
					continue;
				measured = true;
				Check(sample.hasCpu && sample.cpuMs == 5 && sample.gpuMs == 7,
					"live counters changed native CPU/GPU timing boundaries");
			}
			Check(measured && f.profiler.GetResults().empty() && f.profiler.GetCpuPublicationCount() == 0,
				"live counters failed to measure independently of pass results");
			const auto epoch = f.profiler.GetFlatTiming()->epoch;
			const auto reads = f.context.reads;
			f.context.pending = true;
			present(20, false);
			Check(f.context.activeDisjointQueries == 0 && f.context.reads == reads && f.profiler.GetFlatTiming()->samples.empty(),
				"hidden counters polled pending queries or retained timing");
			const auto writes = f.context.writes;
			const auto clock = profilerTestClock;
			for (uint32_t frame = 21; frame < 30; ++frame) {
				f.profiler.BeginFlatPresent(frame, 0);
				f.profiler.CompleteFlatPresent(S_OK);
			}
			Check(f.context.reads == reads && f.context.writes == writes && profilerTestClock == clock,
				"idle live counters touched GPU queries or the CPU clock");
			f.context.pending = false;
			present(30);
			Check(!f.profiler.GetFlatTiming()->samples.back().hasCpu && f.profiler.GetFlatTiming()->epoch > epoch,
				"reopened counters bridged hidden time");
			for (uint32_t frame = 31; frame < 42; ++frame)
				present(frame);
			Check(std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu && s.hasGpu; }),
				"live counters did not resume");
			present(42, true, false);
			Check(f.profiler.GetFlatTiming()->samples.empty() && f.context.activeDisjointQueries == 0,
				"D3D12 presentation retained D3D11 timing");
			f.profiler.Release();
		}
	}

	void LiveCountersPreservePassHistory()
	{
		Fixture f;
		f.Present(0);
		for (uint32_t frame = 1; frame < 16; ++frame) {
			Check(f.profiler.BeginPass("Flat::Pass", false), "pass capture refused");
			f.profiler.EndPass(false);
			f.Present(frame);
		}
		f.profiler.SetUserEnabled(false);
		const auto history = f.profiler.GetResults();
		Check(history.size() == 1, "pass history was not established");
		std::array<float, Profiler::kHistorySize> gpuHistory;
		std::copy_n(history.front().historyBuffer, gpuHistory.size(), gpuHistory.begin());
		const auto epoch = f.profiler.GetHistoryEpoch();
		for (uint32_t frame = 16; frame < 100; ++frame) {
			f.profiler.RequestFlatTiming();
			f.profiler.BeginFlatPresent(frame, 0);
			f.profiler.CompleteFlatPresent(S_OK);
		}
		Check(f.profiler.GetResults().size() == 1 &&
				  std::equal(gpuHistory.begin(), gpuHistory.end(), f.profiler.GetResults().front().historyBuffer) &&
				  f.profiler.GetResults().front().historyCount == history.front().historyCount &&
				  f.profiler.GetHistoryEpoch() == epoch,
			"live counters aged or overwrote retained pass history");
		f.profiler.SetUserEnabled(true);
		for (uint32_t frame = 100; frame < 120; ++frame) {
			if (frame > 100)
				f.profiler.RequestFlatTiming();
			f.profiler.RequestCapture(Profiler::CaptureMode::CPU);
			f.profiler.BeginFlatPresent(frame, 0);
			f.profiler.CompleteFlatPresent(S_OK);
			Check(f.profiler.BeginCpuPass("Flat::CPU"), "live counters blocked CPU-only capture");
			f.profiler.EndCpuPass();
		}
		const auto& samples = f.profiler.GetFlatTiming()->samples;
		const auto handoff = std::ranges::find(samples, 100u, &Util::FlatFrameTiming::Sample::frame);
		Check(handoff != samples.end() && handoff->resolved && handoff->hasGpu,
			"handoff from live counters to an explicit capture stranded a GPU sample");
		Check(std::equal(gpuHistory.begin(), gpuHistory.end(), f.profiler.GetResults().front().historyBuffer) &&
				  f.profiler.GetResults().front().historyCount == history.front().historyCount &&
				  !f.profiler.GetImmediateCpuResults().empty() &&
				  std::ranges::any_of(f.profiler.GetFlatTiming()->samples, [](const auto& s) { return s.hasCpu && s.hasGpu; }),
			"CPU-only capture with live counters changed GPU pass history or lost whole-frame timing");
		uint64_t session = 0;
		Check(f.profiler.StartBoundedCapture(8, false, session), "live counters blocked explicit capture");
		for (uint32_t frame = 120; frame < 140; ++frame)
			f.Present(frame);
		Check(f.profiler.GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Completed,
			"explicit capture did not complete after live counters");
	}

	void AcceptedPresentCadence()
	{
		Util::FlatFrameTiming::History history;
		history.Complete({}, 100, true);
		Check(!history.samples.back().hasFrame, "first Present invented frame cadence");
		history.Complete({}, 125, true);
		Check(history.samples.back().hasFrame && history.samples.back().frameMs == 25, "Present wait missing from cadence");
		const auto epoch = history.epoch;
		history.Complete({}, 120, true);
		Check(history.epoch > epoch && !history.samples.back().hasFrame, "backward clock reused cadence");
		history.Complete({}, 145, false);
		Check(history.samples.empty(), "rejected Present retained cadence");
		history.Complete({}, 170, true);
		Check(!history.samples.back().hasFrame, "cadence bridged a rejected Present");
	}

	void MeasurementAssociation()
	{
		using namespace Util::FlatFrameTiming;
		std::deque<PendingSample<5>> pending;
		pending.push_back({ 10, 1, { 0.25, 0.75, 0, 0, 0 } });
		pending.push_back({ 11, 1, { 0, 1, 0, 0, 0 } });
		std::array<Sample, 2> samples{};
		samples[0].presentId = 10;
		samples[0].cpuMs = 2;
		samples[0].hasCpu = true;
		samples[0].resolved = false;
		samples[1].presentId = 11;
		samples[1].gpuMs = 7;
		samples[1].hasGpu = true;
		std::array<double, 5> gpu{}, cpu{};
		unsigned missingGpu = 0, missingCpu = 0, consumed = 0;
		const auto consume = [&](const auto& original, const Sample* result) {
			++consumed;
			const bool hasGpu = result && result->resolved && result->hasGpu;
			const bool hasCpu = result && result->hasCpu;
			missingGpu += !hasGpu;
			missingCpu += !hasCpu;
			for (std::size_t i = 0; i < gpu.size(); ++i) {
				if (hasGpu)
					gpu[i] += result->gpuMs * original.weights[i];
				if (hasCpu)
					cpu[i] += result->cpuMs * original.weights[i];
			}
		};
		ResolvePending(pending, samples, 15, 1, false, consume);
		Check(consumed == 0, "late result overtook pending frame");
		samples[0].resolved = true;
		samples[0].hasGpu = true;
		samples[0].gpuMs = 4;
		ResolvePending(pending, samples, 16, 1, false, consume);
		ResolvePending(pending, samples, 16, 1, false, consume);
		Check(consumed == 2 && gpu[0] == 1 && gpu[1] == 10 && cpu[0] == 0.5 && cpu[1] == 1.5, "delayed timings changed original block weights or duplicated samples");
		Check(missingGpu == 0 && missingCpu == 1, "missing CPU was fabricated");
		pending.push_back({ 12, 1, {} });
		ResolvePending(pending, samples, 16, 1, true, consume);
		Check(pending.empty() && missingGpu == 1 && missingCpu == 2, "finalization waited for absent metrics");
		pending.push_back({ 10, 1, {} });
		ResolvePending(pending, samples, 16, 2, false, consume);
		Check(missingGpu == 2 && missingCpu == 3, "reset source reused old samples");
		pending.push_back({ 12, 2, {} });
		ResolvePending(pending, samples, 12 + kRetainedFrames, 2, false, consume);
		Check(pending.empty(), "expired query grew pending measurements without bound");
	}
}

int main()
{
	try {
		ObserverAssociation();
		RuntimeIsolation();
		WholeFrameBoundaries();
		PendingAndFailure();
		LateReadinessWaitsForNextPresent();
		ResetAndDisable();
		LiveCountersWithoutPassCapture();
		LiveCountersPreservePassHistory();
		SharedPassRingAndUnsupportedPath();
		AcceptedPresentCadence();
		MeasurementAssociation();
		std::cout << "Flat frame timing and VR isolation cases passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
