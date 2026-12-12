#include "Profiler.h"
#include "Utils/ResourceName.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <cstdlib>
#	include <new>
#	include <thread>

namespace
{
	thread_local std::ptrdiff_t failProfilerAllocationAfter = -1;
	thread_local std::size_t profilerAllocationCount = 0;
	thread_local bool profilerAllocationFailed = false;
}

void* operator new(std::size_t size)
{
	++profilerAllocationCount;
	if (failProfilerAllocationAfter >= 0 && failProfilerAllocationAfter-- == 0) {
		profilerAllocationFailed = true;
		throw std::bad_alloc{};
	}
	if (auto* memory = std::malloc(size ? size : 1))
		return memory;
	throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#endif

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...)
	{
		if (!resource || !std::string_view(format).starts_with("Profiler::"))
			throw std::runtime_error("profiler query lacks a resource name");
	}
}

namespace
{
	using Mode = Profiler::CaptureMode;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void Near(float actual, float expected, const char* message)
	{
		Check(std::isfinite(actual) && std::abs(actual - expected) < 0.001f, message);
	}
	const Profiler::TimerResult& Find(const std::vector<Profiler::TimerResult>& results, std::string_view name)
	{
		const auto found = std::find_if(results.begin(), results.end(), [name](const auto& timer) { return timer.name == name; });
		Check(found != results.end(), "missing timer");
		return *found;
	}
	void Pass(Profiler& profiler, std::string_view name)
	{
		Check(profiler.BeginPass(name, false), "pass refused");
		profiler.EndPass(false);
	}
	struct Fixture
	{
		ID3D11Device device;
		ID3D11DeviceContext context;
		Profiler profiler;
		explicit Fixture(int failedQueryIndex = -1)
		{
			device.failedQueryIndex = failedQueryIndex;
			profiler.Initialize(&device, &context);
			profiler.SetUserEnabled(true);
		}
		void Arm(Mode mode)
		{
			profiler.RequestCapture(mode);
			profiler.EndFrame(0);
		}
		void Drain(uint32_t firstFrame)
		{
			for (uint32_t frame = firstFrame; frame < firstFrame + 8; ++frame)
				profiler.EndFrame(frame);
		}
	};

	struct RecordingObserver final : Profiler::FrameObserver
	{
		bool active = true, finished = false;
		std::vector<uint32_t> cpuFrames, gpuFrames;
		std::vector<bool> cpuQuality, gpuQuality;
		bool WantsCapture() const noexcept override { return active; }
		bool Finished() const noexcept override { return finished; }
		void Boundary(uint32_t) noexcept override {}
		void Cpu(uint32_t frame, const std::vector<Profiler::TimerResult>&, bool valid) noexcept override
		{
			cpuFrames.push_back(frame);
			cpuQuality.push_back(valid);
		}
		void Resolved(uint32_t frame, const std::vector<Profiler::TimerResult>&, bool, bool valid) noexcept override
		{
			gpuFrames.push_back(frame);
			gpuQuality.push_back(valid);
		}
		void Stop(const char*) noexcept override
		{
			active = false;
			finished = true;
		}
	};

	void BackgroundRecording()
	{
		RecordingObserver observer;
		Fixture f;
		const auto idleWrites = f.context.writes, idleReads = f.context.reads;
		const auto idleClock = profilerTestClock;
		for (uint32_t frame = 0; frame < 10; ++frame) {
			Check(!f.profiler.BeginPass("Dormant", false), "disabled recording requested pass work");
			f.profiler.EndFrame(frame);
		}
		Check(f.context.writes == idleWrites && f.context.reads == idleReads, "disabled recording issued GPU queries");
		Check(profilerTestClock == idleClock, "disabled recording read the performance clock");
		Check(f.profiler.SetFrameObserver(&observer), "recording admission failed");
		uint64_t bounded = 0;
		Check(!f.profiler.StartBoundedCapture(3, false, bounded), "bounded capture interrupted recording");
		f.profiler.EndFrame(10);
		for (uint32_t frame = 11; frame <= 13; ++frame) {
			Pass(f.profiler, "Recorded");
			f.profiler.EndFrame(frame);
		}
		f.context.pending = true;
		Pass(f.profiler, "Recorded");
		f.profiler.EndFrame(14);
		Check(!observer.cpuFrames.empty() && observer.cpuFrames.back() == 14, "CPU publication waited for GPU");
		Check(observer.gpuFrames.empty(), "pending GPU produced fabricated results");
		f.context.pending = false;
		observer.active = false;
		f.Drain(15);
		Check(!observer.gpuFrames.empty() && observer.gpuFrames.front() == 11, "delayed GPU lost its source frame");
		Check(observer.gpuQuality.front(), "valid GPU result was lost");
		observer.finished = true;
		f.profiler.EndFrame(24);
		Check(!f.profiler.HasFrameObserver(), "finished recording remained attached");
		const auto writes = f.context.writes, reads = f.context.reads;
		f.Drain(25);
		Check(f.context.writes == writes && f.context.reads == reads, "stopped recording retained GPU work");
		Check(f.profiler.StartBoundedCapture(1, false, bounded), "recording did not release ownership");
		Check(!f.profiler.SetFrameObserver(&observer), "recording interrupted a bounded capture");
	}

	void RecordingQualityAndOwnership()
	{
		RecordingObserver first, second;
		Fixture f;
		Check(f.profiler.SetFrameObserver(&first), "first observer refused");
		Check(!f.profiler.SetFrameObserver(&second) && f.profiler.IsFrameObserver(&first), "another owner replaced the recorder");
		f.profiler.EndFrame(0);
		Pass(f.profiler, "Invalid::Gpu");
		f.profiler.EndFrame(1);
		f.context.disjoint = true;
		first.active = false;
		f.Drain(2);
		Check(!first.gpuQuality.empty() && !first.gpuQuality.front(), "invalid GPU timing was reported as complete");
		f.profiler.ClearTimers();
		Check(first.finished && !f.profiler.HasFrameObserver(), "history reset kept stale recording ownership");
		Check(f.profiler.SetFrameObserver(&second), "owner could not restart");
		f.profiler.SetUserEnabled(false);
		Check(second.finished && !f.profiler.HasFrameObserver(), "profiler disable left recorder active");
	}

	void RecordingCpuQuality()
	{
		RecordingObserver observer;
		Fixture f;
		Check(f.profiler.SetFrameObserver(&observer), "CPU quality observer refused");
		f.profiler.EndFrame(0);
		Check(f.profiler.BeginCpuPass("Invalid::Cpu"), "CPU scope refused");
		profilerTestClock += 2000;
		f.profiler.EndCpuPass();
		f.profiler.EndFrame(1);
		Check(!observer.cpuQuality.back(), "discarded invalid CPU duration looked complete");
		Pass(f.profiler, "Valid");
		f.profiler.EndFrame(2);
		Check(observer.cpuQuality.back(), "invalid CPU state leaked into a later frame");
		Check(f.profiler.BeginPass("Unfinished", false), "GPU-backed scope refused");
		f.profiler.EndFrame(3);
		Check(!observer.cpuQuality.back(), "unfinished GPU-backed CPU scope looked complete");
		f.profiler.Release();
	}

	void RecordingProfilerRestoration()
	{
		RecordingObserver observer, existingProfiler;
		Fixture f;
		f.profiler.SetUserEnabled(false);
		Check(!f.profiler.SetFrameObserver(&observer), "recording enabled profiling without ownership consent");
		Check(f.profiler.SetFrameObserver(&observer, true) && f.profiler.IsUserEnabled(), "recording did not activate owned profiling");
		f.profiler.EndFrame(0);
		Pass(f.profiler, "Owned");
		f.profiler.EndFrame(1);
		observer.active = false;
		f.Drain(2);
		observer.finished = true;
		f.profiler.EndFrame(10);
		Check(!f.profiler.IsUserEnabled() && !f.profiler.HasFrameObserver(), "recording left its owned profiling enabled");
		f.Drain(11);
		const auto clock = profilerTestClock;
		const auto reads = f.context.reads, writes = f.context.writes;
		for (uint32_t frame = 20; frame < 30; ++frame) {
			Check(!f.profiler.BeginPass("Off", false), "stopped recording captured a pass");
			f.profiler.EndFrame(frame);
		}
		Check(clock == profilerTestClock && reads == f.context.reads && writes == f.context.writes, "stopped recording retained clock/query work");
		f.profiler.SetUserEnabled(true);
		Check(f.profiler.SetFrameObserver(&existingProfiler, true), "existing profiler observer refused");
		f.profiler.SetFrameObserver(nullptr);
		Check(f.profiler.IsUserEnabled(), "recording disabled independently enabled profiling");
	}

	void ExternalGpuCaptureIsolation()
	{
		Fixture f;
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "idle profiler enables external queries");
		f.Arm(Mode::CPU);
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "CPU-only capture enables external queries");
		f.Arm(Mode::GPU);
		const auto epoch = f.profiler.GetGpuCaptureEpoch();
		Check(epoch != 0, "GPU capture lacks an external token");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 10, 1.5f), "external sample refused");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 10, 2.5f), "second-eye sample refused");
		Check(f.profiler.GetExternalGpuTimings().empty(), "unfinished stereo frame entered the displayed history");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 11, 0), "measured zero was dropped");
		auto snapshot = f.profiler.GetExternalGpuTimings();
		Check(snapshot.size() == 1 && snapshot[0].history.count == 1, "two eyes produced two frame samples");
		Near(snapshot[0].history.lastMs, 4, "per-frame inference did not sum both eyes");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 9, 3), "older completion replaced a later frame");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 11, -1), "invalid timing entered history");
		Check(f.profiler.GetResults().empty() && f.profiler.GetTotalTimeMs() == 0, "external GPU time double-counted D3D11 totals");
		f.Arm(Mode::Both);
		Check(f.profiler.GetGpuCaptureEpoch() == epoch, "continuous GPU capture invalidated pending samples");
		Check(f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 1), "frame advance refused");
		Check(f.profiler.GetExternalGpuTimings()[0].history.count == 2 && f.profiler.GetExternalGpuTimings()[0].history.lastMs == 0, "completed zero timing disappeared");
		Near(snapshot[0].history.lastMs, 4, "external publication mutated a retained UI snapshot");
		f.profiler.SetUserEnabled(false);
		Check(f.profiler.GetGpuCaptureEpoch() == 0 && !f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 2), "disabled profiler accepted a pending readback");
		f.profiler.SetUserEnabled(true);
		f.Arm(Mode::GPU);
		const auto resumedEpoch = f.profiler.GetGpuCaptureEpoch();
		Check(resumedEpoch && resumedEpoch != epoch && f.profiler.GetExternalGpuTimings().empty(), "new capture reused stale external history");
		Check(!f.profiler.PublishExternalGpuTiming(epoch, "NeuralRendering::Inference", 12, 2), "previous session contaminated resumed capture");
		f.profiler.ClearTimers();
		Check(f.profiler.GetGpuCaptureEpoch() != resumedEpoch && !f.profiler.PublishExternalGpuTiming(resumedEpoch, "NeuralRendering::Inference", 13, 2), "clear admitted old pending timings");
		f.Arm(Mode::CPU);
		Check(f.profiler.GetGpuCaptureEpoch() == 0, "GPU-to-CPU mode transition retained external acquisition");
		f.profiler.Release();
		Check(f.profiler.GetGpuCaptureEpoch() == 0 && f.profiler.GetExternalGpuTimings().empty(), "release retained external history or acquisition");
	}

	void RetainedEvidenceModes()
	{
		using State = Util::PassTimingState;
		for (const auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			Fixture f;
			f.Arm(mode);
			const auto pass = std::make_shared<Util::PassTimingCapture>();
			const auto detail = std::make_shared<Util::PassTimingCapture>();
			const auto clock = profilerTestClock;
			Check(f.profiler.BeginPass("Retained::Pass", false, pass), "retained pass refused");
			const bool detailStarted = f.profiler.BeginDetailPass("Retained::Detail", detail);
			Check(detailStarted == (mode != Mode::CPU), "detail capture ignored source selection");
			if (detailStarted)
				f.profiler.EndDetailPass();
			f.profiler.EndPass(false);
			f.profiler.EndFrame(1);
			f.Drain(2);
			for (const auto& capture : { pass, detail }) {
				const auto sample = capture->Read();
				Check(sample.cpuState == (mode == Mode::Both ? State::Ready : State::Unavailable), "CPU evidence ignored capture mode");
				Check(sample.gpuState == (mode == Mode::CPU ? State::Unavailable : State::Ready), "GPU evidence ignored capture mode");
				if (mode != Mode::CPU)
					Check(sample.capturedFrame == 1, "retained sample lost frame identity");
			}
			if (mode == Mode::GPU)
				Check(profilerTestClock == clock, "GPU-only retained capture sampled CPU clock");
		}
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		for (unsigned frame = 1; frame <= 4; ++frame) {
			const auto capture = std::make_shared<Util::PassTimingCapture>();
			Check(f.profiler.BeginPass("Fallback::Retained", false, capture), "CPU fallback refused");
			f.profiler.EndPass(false);
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
			if (frame == 4) {
				Check(capture->Read().gpuState == State::Unavailable, "fallback left GPU evidence pending");
				Check(capture->Read().cpuState == State::Unavailable, "fallback falsely retained a query sample");
				Check(f.profiler.GetCapturedCpuFrameCount() == frame, "fallback blocked independent CPU publication");
			}
		}
	}

	void QueryAllocationFailure()
	{
		for (const auto mode : { Mode::CPU, Mode::GPU, Mode::Both }) {
			// Allocation order is frame query, then begin/end for each scope.
			for (int failedQuery = 0; failedQuery < 5; ++failedQuery) {
				Fixture f(failedQuery);
				f.Arm(mode);
				const auto clock = profilerTestClock;
				const bool nested = failedQuery >= 3;
				if (nested)
					Check(f.profiler.BeginPass("Parent::Healthy", false), "healthy parent refused");
				const bool acquired = f.profiler.BeginPass("Child::MissingQuery", false);
				Check(acquired == (mode != Mode::GPU), "query failure ignored capture mode");
				if (acquired)
					f.profiler.EndPass(false);
				if (nested)
					f.profiler.EndPass(false);
				f.profiler.EndFrame(1);
				if (mode == Mode::GPU) {
					Check(profilerTestClock == clock, "GPU-only query failure sampled CPU clock");
					Check(f.profiler.GetCpuPublicationCount() == 0, "GPU-only failure published CPU timing");
				} else {
					Check(f.profiler.GetCapturedCpuFrameCount() == 1 && f.profiler.GetCpuPublicationCount() == 1, "query failure delayed CPU publication");
					Near(Find(f.profiler.GetImmediateCpuResults(), "Child::MissingQuery").cpuTimeMs, 1, "query failure lost CPU fallback");
					Near(f.profiler.GetImmediateCpuTotalTimeMs(), nested ? 3.0f : 1.0f, "query failure corrupted CPU nesting");
				}
				if (mode == Mode::CPU || failedQuery == 0)
					Check(f.context.writes == 0, "unavailable GPU frame issued query writes");
				f.Drain(2);
				for (const auto& timer : f.profiler.GetResults()) {
					if (timer.name == "Child::MissingQuery")
						Check(!timer.hasGpu && !timer.activeGpu && timer.historyCount == 0, "missing query fabricated a GPU sample");
				}
				if (nested && mode != Mode::CPU)
					Check(Find(f.profiler.GetResults(), "Parent::Healthy").hasGpu, "failed child discarded healthy parent GPU timing");

				f.device.failedQueryIndex = -1;
				f.device.queryCreations = 0;
				f.profiler.Initialize(&f.device, &f.context);
				f.Arm(Mode::Both);
				Pass(f.profiler, "Recovered::Pass");
				f.profiler.EndFrame(1);
				f.Drain(2);
				const auto& recovered = Find(f.profiler.GetResults(), "Recovered::Pass");
				Check(recovered.hasCpu && recovered.hasGpu, "device reinitialization did not recover timing");
			}
		}
	}

	void CpuOnlyAndModeSwitch()
	{
		Fixture f;
		f.Arm(Mode::CPU);
		Check(f.profiler.BeginPass("Root::Outer", false), "CPU-only GPU scope refused");
		Check(f.profiler.BeginCpuPass("Root::Child"), "CPU child refused");
		profilerTestClock += 5;
		f.profiler.EndCpuPass();
		f.profiler.EndPass(false);
		f.profiler.RequestCapture(Mode::CPU);
		f.profiler.EndFrame(1);
		const auto& root = Find(f.profiler.GetImmediateCpuResults(), "Root::Outer");
		const auto& child = Find(f.profiler.GetImmediateCpuResults(), "Root::Child");
		Near(root.cpuTimeMs + child.cpuTimeMs, root.GetOutermostCpuHistorySample(0), "CPU-only nesting double counted");
		Near(child.GetOutermostCpuHistorySample(0), 0, "same feature child counted in feature total");
		Check(f.context.writes == 0 && f.profiler.GetCapturedCpuFrameCount() == 1, "CPU-only publication acquired GPU queries or lagged");
		Check(f.profiler.GetCapturedFrameCount() == 0, "paired publication did not retain its frame");
		f.profiler.RequestCapture(Mode::GPU);
		f.profiler.EndFrame(2);
		Check(!Find(f.profiler.GetImmediateCpuResults(), "Root::Outer").activeCpu, "empty CPU cycle retained activity");
		Near(f.profiler.GetImmediateCpuTotalTimeMs(), 0, "empty CPU cycle retained a total");
		const auto cpuClock = profilerTestClock;
		Pass(f.profiler, "Gpu::Only");
		Check(!f.profiler.BeginCpuPass("Cpu::Excluded"), "GPU-only mode acquired CPU timing");
		f.profiler.EndFrame(3);
		Check(profilerTestClock == cpuClock && f.context.writes != 0, "GPU-only mode read QPC or omitted GPU queries");
		Check(f.profiler.GetCapturedCpuFrameCount() == 2 && f.profiler.GetCpuPublicationCount() == 2, "GPU-only mode rewrote CPU provenance");
		f.Drain(4);
		Check(f.profiler.GetCapturedFrameCount() == 3, "GPU-only result did not drain");
		f.profiler.ClearTimers();
		f.Drain(12);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "cleared results resurrected");
		Check(f.profiler.GetCpuPublicationCount() == 0, "clear retained CPU publication identity");
	}

	void PendingGpuDoesNotBlockCpu()
	{
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		for (uint32_t frame = 1; frame <= 9; ++frame) {
			Pass(f.profiler, frame <= 3 ? "Gpu::Queued" : "Cpu::Fallback");
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
			Check(f.profiler.GetCapturedCpuFrameCount() == frame && f.profiler.GetCpuPublicationCount() == frame, "pending GPU blocked CPU publication");
			Near(f.profiler.GetImmediateCpuTotalTimeMs(), 1, "CPU measurements merged across engine frames");
		}
		Check(f.profiler.GetCapturedFrameCount() == 0, "pending GPU data was published");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::Fallback").cpuHistoryCount == 6, "CPU fallback history lost frames");
		const auto writes = f.context.writes;
		f.context.pending = false;
		f.Drain(10);
		Check(f.profiler.GetCapturedFrameCount() == 3 && f.context.writes == writes, "draining fabricated a GPU frame");
		Check(std::none_of(f.profiler.GetResults().begin(), f.profiler.GetResults().end(), [](const auto& timer) { return timer.name == "Cpu::Fallback"; }), "unpaired CPU frames contaminated the paired view");
	}

	void CapacityAndMixedNesting()
	{
		Fixture f;
		f.Arm(Mode::Both);
		Check(f.profiler.BeginPass("Root::Outer", false), "GPU root refused");
		for (uint32_t index = 1; index < Profiler::kMaxTimers; ++index) {
			Pass(f.profiler, "Root::Repeated");
			// Adjacent scopes share a boundary tick, keeping even the larger ring below the duration limit.
			--profilerTestClock;
			--f.context.clock;
		}
		Pass(f.profiler, "Child::Overflow");
		f.profiler.EndPass(false);
		f.profiler.EndFrame(1);
		Check(f.profiler.GetSlotRefusals() == 1, "GPU capacity refusal not counted");
		const auto& results = f.profiler.GetImmediateCpuResults();
		float sum = 0;
		for (const auto& result : results)
			sum += result.cpuTimeMs;
		Near(sum, Find(results, "Root::Outer").GetOutermostCpuHistorySample(0), "CPU fallback did not subtract from GPU-backed parent");
		Check(Find(results, "Child::Overflow").activeCpu, "GPU capacity discarded CPU sample");
		Check(Find(results, "Root::Repeated").cpuHistoryCount == 1, "repeated name pushed multiple history samples");
		f.Drain(2);
		Near(f.profiler.GetResolvedCpuTotalTimeMs(), sum, "paired CPU accounting changed");
		Fixture cpu;
		cpu.Arm(Mode::CPU);
		for (uint32_t index = 0; index < Profiler::kMaxTimers; ++index)
			Pass(cpu.profiler, "Cpu::Pass");
		Check(!cpu.profiler.BeginPass("Cpu::Overflow", false) && cpu.profiler.GetCpuSlotRefusals() == 1, "CPU capacity was not bounded or diagnosed");
	}

	void PartialRingDrain()
	{
		for (uint32_t count : { 1u, 2u }) {
			for (int mode = 0; mode < 3; ++mode) {
				Fixture f;
				f.Arm(Mode::Both);
				for (uint32_t frame = 1; frame <= count; ++frame) {
					Pass(f.profiler, "Gpu::Partial");
					f.profiler.RequestCapture(frame < count ? Mode::Both : mode == 1 ? Mode::CPU :
																					   Mode::None);
					f.profiler.EndFrame(frame);
				}
				if (mode == 2)
					f.profiler.SetUserEnabled(false);
				const auto writes = f.context.writes;
				f.Drain(count + 1);
				Check(f.profiler.GetCapturedFrameCount() == count && f.context.writes == writes, "partial GPU ring failed to drain without new acquisition");
			}
		}
	}

	void BoundedCaptureIsolation()
	{
		Fixture f;
		f.context.pending = true;
		uint64_t id = 0;
		Check(f.profiler.StartBoundedCapture(3, true, id), "bounded capture refused");
		f.profiler.EndFrame(0);
		for (uint32_t frame = 1; frame <= 6; ++frame) {
			Pass(f.profiler, frame <= 3 ? "Capture::Owned" : "Cpu::Independent");
			f.profiler.RequestCapture(Mode::CPU);
			f.profiler.EndFrame(frame);
		}
		Check(f.profiler.GetBoundedCaptureProgress().submittedFrames == 3 && f.profiler.GetBoundedCaptureProgress().resolvedFrames == 0, "independent CPU publication completed a pending bounded capture");
		f.context.pending = false;
		f.Drain(7);
		const auto* captured = f.profiler.GetBoundedCaptureResults(id);
		Check(f.profiler.GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Completed && captured && captured->size() == 1, "bounded capture lost ownership or failed to complete");
		Check(captured->front().cpuHistoryCount == 3 && captured->front().historyCount == 3, "bounded CPU/GPU frame histories diverged");

		Fixture mid;
		mid.Arm(Mode::Both);
		Check(mid.profiler.BeginPass("Before::Session", false), "pre-session pass refused");
		Check(mid.profiler.StartBoundedCapture(1, false, id), "mid-frame bounded capture refused");
		mid.profiler.EndPass(false);
		mid.profiler.EndFrame(1);
		Check(mid.profiler.GetBoundedCaptureProgress().submittedFrames == 0, "session claimed a pre-existing frame");
		Pass(mid.profiler, "Session::Owned");
		mid.profiler.EndFrame(2);
		mid.Drain(3);
		captured = mid.profiler.GetBoundedCaptureResults(id);
		Check(captured && captured->size() == 1 && captured->front().name == "Session::Owned", "mid-frame start contaminated bounded results");
	}

	void BoundedSparseTimings()
	{
		for (bool aligned : { false, true }) {
			Fixture f;
			uint64_t id = 0;
			Check(f.profiler.StartBoundedCapture(4, false, id, aligned), "sparse capture refused");
			f.profiler.EndFrame(0);
			for (uint32_t frame = 1; frame <= 4; ++frame) {
				Pass(f.profiler, "Base::Always");
				if (frame == 2)
					Pass(f.profiler, "Sparse::Late");
				if (frame == 3) {
					Check(f.profiler.BeginCpuPass("Sparse::Late"), "late CPU timer refused");
					f.profiler.EndCpuPass();
				}
				f.profiler.EndFrame(frame);
			}
			f.Drain(5);
			const auto progress = f.profiler.GetBoundedCaptureProgress();
			const auto* results = f.profiler.GetBoundedCaptureResults(id);
			Check(progress.state == Profiler::CaptureSessionState::Completed && !progress.invalidGpuFrames &&
					  !progress.invalidCpuFrames && results,
				"sparse valid frames were rejected");
			const auto& sparse = Find(*results, "Sparse::Late");
			Check(sparse.historyCount == (aligned ? 4u : 3u) && sparse.cpuHistoryCount == (aligned ? 4u : 3u),
				"optional sparse alignment changed legacy captures or lost frames");
			if (aligned) {
				Near(sparse.GetHistorySample(0), 0, "GPU pre-observation idle frame was lost");
				Near(sparse.GetCpuHistorySample(0), 0, "CPU pre-observation idle frame was lost");
				Near(sparse.avgMs, .25f, "sparse GPU mean was biased toward active frames");
				Near(sparse.cpuAvgMs, .5f, "sparse CPU mean was biased toward active frames");
				Near(sparse.GetHistorySample(2), 0, "CPU-only update fabricated GPU work");
			}
		}
	}

	void BoundedInvalidTimings()
	{
		for (int failure = 0; failure < 5; ++failure) {
			Fixture f(failure == 3 ? 1 : -1);
			uint64_t id = 0;
			Check(f.profiler.StartBoundedCapture(1, false, id, true), "invalid-data capture refused");
			f.profiler.EndFrame(0);
			Check(f.profiler.BeginPass("Measured::Pass", false), "pass refused instead of falling back to CPU");
			if (failure == 4)
				profilerTestClock -= 10;
			f.profiler.EndPass(false);
			f.profiler.EndFrame(1);
			f.context.disjoint = failure == 0;
			f.context.failed = failure == 1;
			f.context.timestampsFailed = failure == 2;
			f.Drain(2);
			const auto progress = f.profiler.GetBoundedCaptureProgress();
			Check(progress.state == Profiler::CaptureSessionState::Completed && progress.resolvedFrames == 1,
				"invalid queries did not resolve bounded progress");
			Check(progress.invalidGpuFrames == (failure == 4 ? 0u : 1u) &&
					  progress.invalidCpuFrames == (failure == 4 ? 1u : 0u),
				"query errors were silently converted to valid idle timings");
		}
	}

	void RequestsRemovalAndReinitialization()
	{
		Fixture f;
		f.profiler.RequestCapture(Mode::CPU);
		f.profiler.RequestCapture(Mode::GPU);
		f.profiler.EndFrame(0);
		Pass(f.profiler, "Feature::Both");
		f.profiler.EndFrame(1);
		Check(f.context.writes > 0 && f.profiler.GetCpuPublicationCount() == 1, "capture requests did not combine");
		f.profiler.ClearTimersForFeature("Feature");
		f.Drain(2);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "feature removal resurrected queued data");
		f.profiler.Initialize(&f.device, &f.context);
		Check(f.profiler.GetCpuPublicationCount() == 0 && f.profiler.GetImmediateCpuResults().empty(), "reinitialization retained CPU data");
	}

	void LateGpuReadinessDoesNotClaimCpuFallback()
	{
		Fixture f;
		f.context.pending = true;
		f.Arm(Mode::Both);
		uint64_t id = 0;
		for (uint32_t frame = 1; frame <= 3; ++frame) {
			Pass(f.profiler, "Before::Queued");
			if (frame == 3)
				Check(f.profiler.StartBoundedCapture(1, false, id), "queued-ring session refused");
			f.profiler.RequestCapture(Mode::Both);
			f.profiler.EndFrame(frame);
		}
		Pass(f.profiler, "Cpu::Unpaired");
		f.context.pending = false;
		Pass(f.profiler, "Cpu::LateUnpaired");
		f.profiler.EndFrame(4);
		Check(f.profiler.GetBoundedCaptureProgress().submittedFrames == 0, "late GPU readiness claimed a CPU fallback as a paired frame");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::Unpaired").activeCpu, "unpaired CPU result was lost");
		Check(Find(f.profiler.GetImmediateCpuResults(), "Cpu::LateUnpaired").activeCpu, "late unpaired CPU result was lost");
		Pass(f.profiler, "Capture::Paired");
		f.profiler.EndFrame(5);
		f.Drain(6);
		const auto* results = f.profiler.GetBoundedCaptureResults(id);
		Check(results && results->size() == 1 && results->front().name == "Capture::Paired", "bounded results contain an unpaired fallback");
	}

	void RefusedGpuFrameStaysClosed()
	{
		enum class FirstScope
		{
			Pass,
			Detail,
			RenderTarget
		};
		for (const auto mode : { Mode::GPU, Mode::Both }) {
			for (const auto first : { FirstScope::Pass, FirstScope::Detail, FirstScope::RenderTarget }) {
				Fixture f;
				f.context.pending = true;
				f.Arm(mode);
				for (uint32_t frame = 1; frame <= Profiler::kFrameLatency; ++frame) {
					Pass(f.profiler, "Frame::Early");
					Pass(f.profiler, "Frame::Late");
					f.profiler.RequestCapture(mode);
					if (frame == Profiler::kFrameLatency && first == FirstScope::RenderTarget)
						f.profiler.RequestRenderTargetCapture(true);
					f.profiler.EndFrame(frame);
				}
				const auto writes = f.context.writes;
				const auto evidence = std::make_shared<Util::PassTimingCapture>();
				if (first == FirstScope::Pass) {
					const bool started = f.profiler.BeginPass("Frame::Early", false);
					Check(started == (mode == Mode::Both), "refused first pass ignored CPU selection");
					if (started)
						f.profiler.EndPass(false);
				} else if (first == FirstScope::Detail) {
					Check(!f.profiler.BeginDetailPass("Frame::Detail", evidence), "pending detail acquired GPU timing");
				} else {
					f.profiler.CountRenderTargetDraw(0, 0);
				}
				const auto reads = f.context.reads;
				f.context.pending = false;
				const auto lateEvidence = std::make_shared<Util::PassTimingCapture>();
				const bool started = f.profiler.BeginPass("Frame::Late", false, lateEvidence);
				Check(started == (mode == Mode::Both), "late readiness reopened a refused GPU frame");
				if (started)
					f.profiler.EndPass(false);
				Check(lateEvidence->Read().gpuState == Util::PassTimingState::Unavailable, "refused late pass retained GPU evidence");
				Check(!f.profiler.BeginDetailPass("Frame::LateDetail", std::make_shared<Util::PassTimingCapture>()), "late detail reopened a refused GPU frame");
				f.profiler.CountRenderTargetDraw(0, 0);
				Check(f.context.reads == reads && f.context.writes == writes, "refused frame retried GPU queries mid-frame");
				f.profiler.RequestCapture(mode);
				f.profiler.EndFrame(4);
				Check(f.context.reads > reads && f.context.writes == writes, "refused frame did not drain without new GPU work");
				if (mode == Mode::Both)
					Check(Find(f.profiler.GetImmediateCpuResults(), "Frame::Late").activeCpu, "refusal lost independent CPU timing");
				else
					Check(f.profiler.GetCpuPublicationCount() == 0, "GPU-only refusal published CPU timing");
				Pass(f.profiler, "Frame::Early");
				Pass(f.profiler, "Frame::Late");
				f.profiler.EndFrame(5);
				f.Drain(6);
				for (const auto name : { "Frame::Early", "Frame::Late" }) {
					const auto& timer = Find(f.profiler.GetResults(), name);
					Check(timer.historyCount == 4, "refusal fabricated a GPU history sample or prevented recovery");
					Near(timer.avgMs, 1, "partial GPU frame biased timing history");
				}
			}
		}
	}

	void InvalidGpuAndOpenScopeReset()
	{
		for (bool failed : { false, true }) {
			Fixture f;
			f.context.failed = failed;
			f.context.disjoint = !failed;
			f.Arm(Mode::Both);
			Pass(f.profiler, "Cpu::Survives");
			f.profiler.EndFrame(1);
			Near(f.profiler.GetImmediateCpuTotalTimeMs(), 1, "invalid GPU clock discarded immediate CPU measurement");
			f.Drain(2);
			Near(f.profiler.GetResolvedCpuTotalTimeMs(), 1, "invalid GPU clock discarded paired CPU measurement");
		}

		Fixture f;
		f.Arm(Mode::Both);
		Check(f.profiler.BeginPass("Cleared::Gpu", false), "open GPU scope refused");
		Check(f.profiler.BeginCpuPass("Cleared::Cpu"), "open CPU scope refused");
		f.profiler.ClearTimers();
		f.profiler.EndCpuPass();
		f.profiler.EndPass(false);
		f.profiler.EndFrame(1);
		f.Drain(2);
		Check(f.profiler.GetImmediateCpuResults().empty() && f.profiler.GetResults().empty(), "open scopes republished after clear");

		Fixture disabled;
		disabled.Arm(Mode::CPU);
		Check(disabled.profiler.BeginPass("Cpu::Closing", false), "CPU fallback refused");
		disabled.profiler.SetUserEnabled(false);
		disabled.profiler.EndPass(false);
		disabled.profiler.EndFrame(1);
		Near(disabled.profiler.GetImmediateCpuTotalTimeMs(), 1, "disable lost an already-open CPU fallback");
		Check(!disabled.profiler.IsEnabled(), "disable re-enabled acquisition");
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
bool BeginRenderMapSample(Profiler& profiler, std::uint64_t sequence)
{
	for (std::uint32_t draw = 0; draw < 128; ++draw)
		if (profiler.ShouldSampleRenderMapDraw())
			return profiler.BeginRenderMapDrawSample(sequence);
	return false;
}

void RenderMapTimingResetAndDisable()
{
	for (bool stopBeforeReset : { false, true }) {
		Fixture f;
		f.profiler.SetRenderMapTimingCapture(true);
		f.profiler.EndFrame(0);
		Check(BeginRenderMapSample(f.profiler, 100), "reset case did not admit its sample");
		f.profiler.EndPass(false);
		f.profiler.EndFrame(1);
		f.context.pending = true;
		Check(f.profiler.GetPendingRenderMapEventTimingCount() == 1, "sample was not tracked before reset");
		if (stopBeforeReset)
			f.profiler.SetRenderMapTimingCapture(false);
		f.profiler.SetUserEnabled(false);
		f.profiler.ClearTimers();
		Check(f.profiler.GetPendingRenderMapEventTimingCount() == 0, "history reset stranded discarded sample queries");
		if (!stopBeforeReset)
			f.profiler.SetRenderMapTimingCapture(false);
		Check(f.profiler.IsRenderMapTimingDrained(), "reset capture did not complete its drain");
		Profiler::RenderMapTimingSnapshot snapshot;
		Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot) && snapshot.eventTimings.size() == 1,
			"reset lost the discarded sample's event identity");
		Check(snapshot.eventTimings.front().status == Profiler::RenderMapEventTimingStatus::kQueryUnavailable,
			"discarded timing still claims a pending or observed query");
		f.profiler.FinishRenderMapTimingDrain();
		f.context.pending = false;
		f.Drain(2);
		Check(f.profiler.GetPendingRenderMapEventTimingCount() == 0, "reset sample count was decremented twice");
		f.profiler.SetRenderMapTimingCapture(true);
		f.profiler.EndFrame(10);
		Check(BeginRenderMapSample(f.profiler, 200), "history reset prevented the next capture");
		f.profiler.EndPass(false);
		f.profiler.EndFrame(11);
		f.profiler.SetRenderMapTimingCapture(false);
		f.Drain(12);
		Check(f.profiler.IsRenderMapTimingDrained(), "replacement capture failed to drain");
		Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot) && snapshot.eventTimings.size() == 1 &&
				  snapshot.eventTimings.front().eventSequence == 200 &&
				  snapshot.eventTimings.front().status == Profiler::RenderMapEventTimingStatus::kObserved,
			"replacement capture inherited stale timing state");
		f.profiler.FinishRenderMapTimingDrain();
	}

	for (bool clearOpenScope : { false, true }) {
		Fixture f;
		f.profiler.SetRenderMapTimingCapture(true);
		f.profiler.EndFrame(0);
		Check(BeginRenderMapSample(f.profiler, 300), "open-scope case did not admit its sample");
		if (clearOpenScope) {
			f.profiler.EndPass(false);
			f.profiler.EndFrame(1);
			Check(BeginRenderMapSample(f.profiler, 400), "second frame did not admit its open sample");
		}
		f.profiler.SetUserEnabled(false);
		if (clearOpenScope)
			f.profiler.ClearTimers();
		Check(f.profiler.GetPendingRenderMapEventTimingCount() == 1, "reset did not retain only the open frame's sample");
		f.profiler.SetRenderMapTimingCapture(false);
		Check(!f.profiler.IsRenderMapTimingDrained(), "an open sample was reported drained");
		f.profiler.EndPass(false);
		f.profiler.EndFrame(2);
		f.Drain(3);
		Check(f.profiler.IsRenderMapTimingDrained(), "UI disable stranded an open sample");
		Profiler::RenderMapTimingSnapshot snapshot;
		Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot) && snapshot.eventTimings.size() == (clearOpenScope ? 2 : 1),
			"UI disable lost the open sample");
		if (clearOpenScope)
			Check(snapshot.eventTimings.front().status == Profiler::RenderMapEventTimingStatus::kQueryUnavailable,
				"reset did not retire the earlier frame's sample");
		Check(snapshot.eventTimings.back().status == (clearOpenScope ?
															 Profiler::RenderMapEventTimingStatus::kInvalidDuration :
															 Profiler::RenderMapEventTimingStatus::kObserved),
			"open sample did not resolve with the expected availability");
		f.profiler.FinishRenderMapTimingDrain();
	}
}

void RenderMapTimingDrainPublishesCompleteSnapshot()
{
	for (std::uint32_t iteration = 0; iteration < 16; ++iteration) {
		Fixture f;
		f.profiler.SetUserEnabled(false);
		f.profiler.SetRenderMapTimingCapture(true);
		f.profiler.EndFrame(0);
		Check(BeginRenderMapSample(f.profiler, 100), "publication case did not admit its sample");
		f.profiler.EndPass(false);
		for (std::uint32_t timer = 0; timer < 128; ++timer)
			Pass(f.profiler, "Publication::" + std::to_string(timer));
		f.profiler.EndFrame(1);
		f.profiler.SetRenderMapTimingCapture(false);
		std::atomic_bool readerReady{ false };
		bool copied = false;
		Profiler::RenderMapTimingSnapshot snapshot;
		std::jthread reader([&](std::stop_token stop) {
			readerReady.store(true, std::memory_order_release);
			while (!stop.stop_requested() && !f.profiler.IsRenderMapTimingDrained())
				std::this_thread::yield();
			if (f.profiler.IsRenderMapTimingDrained()) {
				copied = f.profiler.CopyRenderMapTimingSnapshot(snapshot);
				f.profiler.FinishRenderMapTimingDrain();
			}
		});
		while (!readerReady.load(std::memory_order_acquire))
			std::this_thread::yield();
		f.Drain(2);
		reader.request_stop();
		reader.join();
		Check(copied && snapshot.profilerFrame == 1 && snapshot.gpuFrameValid && snapshot.timers.size() == 129,
			"drained reader observed an incomplete timing snapshot header");
		Check(snapshot.eventTimings.size() == 1 &&
				  snapshot.eventTimings.front().status == Profiler::RenderMapEventTimingStatus::kObserved,
			"drained reader observed incomplete event results");
	}
}

std::size_t RunRenderMapTimingAllocationFailure(std::ptrdiff_t failAfter, bool bounded,
	std::uint32_t& invalidPublications, std::uint32_t& retriedFrames)
{
	Fixture f;
	const std::string aggregateName = "Allocation::Aggregate" + std::string(128, 'a');
	const std::string cpuName = "Allocation::Cpu" + std::string(96, 'c');
	f.profiler.SetRenderMapTimingCapture(true);
	f.profiler.RequestCapture(Mode::Both);
	f.profiler.EndFrame(0);
	Pass(f.profiler, "Short::Initial");
	Check(BeginRenderMapSample(f.profiler, 100), "allocation case did not admit its initial sample");
	f.profiler.EndPass(false);
	Pass(f.profiler, aggregateName);
	Check(f.profiler.BeginCpuPass(cpuName), "allocation case did not admit its initial CPU scope");
	f.profiler.EndCpuPass();
	f.profiler.EndFrame(1);
	f.Drain(2);
	Profiler::RenderMapTimingSnapshot snapshot;
	Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot) && snapshot.profilerFrame == 1 && snapshot.gpuFrameValid,
		"allocation case did not publish its preceding valid snapshot");
	// Retain the old snapshot while changing string capacities in the next publication.
	f.profiler.ClearTimersForFeature("Short");
	std::uint64_t session = 0;
	if (bounded)
		Check(f.profiler.StartBoundedCapture(1, false, session), "allocation case did not start its bounded capture");
	else
		f.profiler.RequestCapture(Mode::Both);
	f.profiler.EndFrame(10);
	Check(BeginRenderMapSample(f.profiler, 200), "allocation case did not admit its final sample");
	f.profiler.EndPass(false);
	Pass(f.profiler, aggregateName);
	Check(f.profiler.BeginCpuPass(cpuName), "allocation case did not admit its final CPU scope");
	f.profiler.EndCpuPass();
	f.profiler.EndFrame(11);
	f.profiler.SetRenderMapTimingCapture(false);
	profilerAllocationCount = 0;
	profilerAllocationFailed = false;
	failProfilerAllocationAfter = failAfter;
	try {
		f.Drain(12);
	} catch (const std::bad_alloc&) {
	}
	failProfilerAllocationAfter = -1;
	const auto allocations = profilerAllocationCount;
	Check(failAfter < 0 || profilerAllocationFailed, "requested profiler allocation failure was not exercised");
	if (!f.profiler.IsRenderMapTimingDrained()) {
		++retriedFrames;
		f.Drain(20);
	}
	Check(f.profiler.IsRenderMapTimingDrained() && f.profiler.GetPendingRenderMapEventTimingCount() == 0,
		"allocation failure stranded the consumed frame's event timings");
	Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot) && snapshot.profilerFrame == 11,
		"allocation failure exposed the preceding snapshot as current");
	Check(snapshot.eventTimings.size() == 2 &&
			  snapshot.eventTimings.back().eventSequence == 200 &&
			  std::all_of(snapshot.eventTimings.begin(), snapshot.eventTimings.end(), [](const auto& event) {
				  return event.status == Profiler::RenderMapEventTimingStatus::kObserved;
			  }),
		"allocation failure lost resolved samples or retired pending event data");
	if (snapshot.timers.empty()) {
		++invalidPublications;
		Check(!snapshot.gpuFrameValid && !snapshot.cpuFrameValid,
			"failed aggregate publication retained valid header flags");
	}
	f.Drain(30);
	Check(f.profiler.GetPendingRenderMapEventTimingCount() == 0, "allocation recovery retired the same queries twice");
	f.profiler.FinishRenderMapTimingDrain();
	if (bounded)
		f.profiler.CancelBoundedCapture(session);
	f.profiler.SetRenderMapTimingCapture(true);
	f.profiler.EndFrame(40);
	Check(BeginRenderMapSample(f.profiler, 300), "allocation failure prevented a subsequent capture");
	f.profiler.EndPass(false);
	f.profiler.EndFrame(41);
	f.profiler.SetRenderMapTimingCapture(false);
	f.Drain(42);
	Check(f.profiler.IsRenderMapTimingDrained() && f.profiler.CopyRenderMapTimingSnapshot(snapshot) &&
			  snapshot.eventTimings.size() == 1 && snapshot.eventTimings.front().eventSequence == 300 &&
			  snapshot.eventTimings.front().status == Profiler::RenderMapEventTimingStatus::kObserved,
		"subsequent capture inherited allocation-failure timing state");
	f.profiler.FinishRenderMapTimingDrain();
	return allocations;
}

void RenderMapTimingAllocationFailureRetirement()
{
	std::uint32_t invalidPublications = 0;
	std::uint32_t retriedFrames = 0;
	for (bool bounded : { false, true }) {
		const auto allocations = RunRenderMapTimingAllocationFailure(-1, bounded, invalidPublications, retriedFrames);
		for (std::size_t allocation = 0; allocation < allocations; ++allocation)
			RunRenderMapTimingAllocationFailure(static_cast<std::ptrdiff_t>(allocation), bounded, invalidPublications, retriedFrames);
	}
	Check(invalidPublications != 0, "allocation sweep did not exercise failed aggregate publication");
	Check(retriedFrames != 0, "allocation sweep did not exercise in-flight frame retry");
}

	void RenderMapTimingCaptureAndDrawBudget()
	{
		Fixture f;
		Profiler::RenderMapTimingSnapshot snapshot;
		f.profiler.SetUserEnabled(false);
		f.profiler.SetRenderMapTimingCapture(true);
		f.profiler.EndFrame(0);
		uint32_t accepted = 0;
		for (uint32_t draw = 0; draw < 128u * 9u; ++draw) {
			if (f.profiler.ShouldSampleRenderMapDraw()) {
				const auto sequence = 1000u + draw;
				if (f.profiler.BeginRenderMapDrawSample(sequence)) {
					++accepted;
					f.profiler.EndPass(false);
				}
			}
		}
		Check(accepted == 8, "draw sampler did not enforce one-in-128 and eight-per-profiler-frame bounds");
		f.profiler.EndFrame(1);
		f.profiler.SetRenderMapTimingCapture(false);
		Check(!f.profiler.IsRenderMapTimingDrained(), "stop did not retain pending event queries for asynchronous resolution");
		f.Drain(2);
		Check(f.profiler.IsRenderMapTimingDrained(), "event timing query ring did not drain without a four-frame capture");
		Check(f.profiler.CopyRenderMapTimingSnapshot(snapshot), "resolved profiler frame did not publish RenderMap timing snapshot");
		Check(snapshot.gpuFrameValid, "valid profiler frame was marked invalid in RenderMap snapshot");
		Check(snapshot.eventTimings.size() == 8, "event timing snapshot did not retain each accepted event sequence");
		for (const auto& event : snapshot.eventTimings) {
			Check(event.status == Profiler::RenderMapEventTimingStatus::kObserved,
				"event-aligned GPU timing did not resolve to an observed timestamp");
			Check(event.eventSequence >= 1000u, "event timing lost its RenderMap event sequence");
		}
		Check(!f.profiler.IsUserEnabled(), "RenderMap event timing silently enabled the user's profiler");
		f.profiler.FinishRenderMapTimingDrain();
	}
#endif

int main()
{
	try {
		ExternalGpuCaptureIsolation();
		BackgroundRecording();
		RecordingQualityAndOwnership();
		RecordingCpuQuality();
		RecordingProfilerRestoration();
		RetainedEvidenceModes();
		QueryAllocationFailure();
		CpuOnlyAndModeSwitch();
		PendingGpuDoesNotBlockCpu();
		CapacityAndMixedNesting();
		PartialRingDrain();
		BoundedCaptureIsolation();
		BoundedSparseTimings();
		BoundedInvalidTimings();
		RequestsRemovalAndReinitialization();
		LateGpuReadinessDoesNotClaimCpuFallback();
		RefusedGpuFrameStaysClosed();
		InvalidGpuAndOpenScopeReset();
#ifdef DEVBENCH_BRIDGE_ENABLED
		RenderMapTimingResetAndDisable();
		RenderMapTimingDrainPublishesCompleteSnapshot();
		RenderMapTimingAllocationFailureRetirement();
		RenderMapTimingCaptureAndDrawBudget();
#endif
		std::cout << "Profiler capture regression cases passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
