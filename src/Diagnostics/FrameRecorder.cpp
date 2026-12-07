#include "Diagnostics/FrameRecorder.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include "Features/Upscaling.h"
#	include "Globals.h"
#	ifdef ENABLE_SKYRIM_VR
#		include "Utils/OpenVRFrameTiming.h"
#	endif

#	include <Windows.h>
#	include <algorithm>
#	include <atomic>
#	include <intrin.h>
#	include <limits>
#	include <mutex>

namespace CSX::Diagnostics::FrameRecorder
{
	namespace
	{
		enum class State : std::uint8_t
		{
			Idle,
			Pending,
			Recording,
		};

		struct Sample
		{
			std::int64_t qpc = 0;
			std::uint64_t tsc = 0;
			std::uint64_t threadCycles = 0;
			std::uint64_t processCycles = 0;
			std::uint32_t threadId = 0;
			bool qpcValid = false;
			bool threadCyclesValid = false;
			bool processCyclesValid = false;
		};

		struct Recorder
		{
			std::atomic<State> state{ State::Idle };
			std::mutex mutex;
			std::uint64_t id = 0;
			std::uint32_t presentThreadId = 0;
			bool full = false;
			const char* error = "";
			std::vector<Frame> frames;
			Sample first;
			Sample last;
			std::int64_t qpcFrequency = 0;
		};

		Recorder& Get()
		{
			static Recorder recorder;
			return recorder;
		}

		Sample TakeSample()
		{
			Sample sample;
			LARGE_INTEGER qpc{};
			sample.qpcValid = QueryPerformanceCounter(&qpc) != 0;
			sample.qpc = qpc.QuadPart;
			sample.tsc = __rdtsc();
			sample.threadId = GetCurrentThreadId();
			sample.threadCyclesValid = QueryThreadCycleTime(GetCurrentThread(), &sample.threadCycles) != 0;
			sample.processCyclesValid = QueryProcessCycleTime(GetCurrentProcess(), &sample.processCycles) != 0;
			return sample;
		}

		std::optional<std::uint32_t> ObservedCompositorFrame()
		{
#	ifdef ENABLE_SKYRIM_VR
			if (globals::game::isVR) {
				bool faulted = false;
				auto* compositor = Util::OpenVRFrameTiming::TryResolveCompositor(&faulted);
				vr::Compositor_FrameTiming timing{};
				if (!faulted && Util::OpenVRFrameTiming::TryGetFrameTiming(compositor, &timing, &faulted) && !faulted)
					return timing.m_nFrameIndex;
			}
#	endif
			return std::nullopt;
		}
	}

	bool Start(std::uint64_t& id, std::string& error)
	{
		auto& recorder = Get();
		std::scoped_lock lock(recorder.mutex);
		if (recorder.state.load(std::memory_order_relaxed) != State::Idle) {
			error = "a recording is already pending or running";
			return false;
		}
		if (recorder.id == std::numeric_limits<std::uint64_t>::max()) {
			error = "recording IDs exhausted";
			return false;
		}
		LARGE_INTEGER frequency{};
		if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
			error = "performance counter frequency unavailable";
			return false;
		}
		try {
			recorder.frames.reserve(MaxFrames);
		} catch (...) {
			error = "could not reserve the bounded frame buffer";
			return false;
		}
		recorder.frames.clear();
		recorder.error = "";
		recorder.full = false;
		recorder.presentThreadId = 0;
		recorder.first = {};
		recorder.last = {};
		recorder.qpcFrequency = frequency.QuadPart;
		id = ++recorder.id;
		recorder.state.store(State::Pending, std::memory_order_release);
		return true;
	}

	bool Stop(std::uint64_t id)
	{
		auto& recorder = Get();
		std::scoped_lock lock(recorder.mutex);
		if (id != recorder.id || recorder.state.load(std::memory_order_relaxed) == State::Idle)
			return false;
		recorder.state.store(State::Idle, std::memory_order_release);
		return true;
	}

	Status GetStatus()
	{
		auto& recorder = Get();
		std::scoped_lock lock(recorder.mutex);
		return { .id = recorder.id,
			.recording = recorder.state.load(std::memory_order_relaxed) != State::Idle,
			.pending = recorder.state.load(std::memory_order_relaxed) == State::Pending,
			.full = recorder.full,
			.frames = recorder.frames.size(),
			.presentThreadId = recorder.presentThreadId,
			.error = recorder.error };
	}

	Page Read(std::size_t offset, std::size_t limit)
	{
		auto& recorder = Get();
		std::scoped_lock lock(recorder.mutex);
		Page page;
		page.status = { .id = recorder.id,
			.recording = recorder.state.load(std::memory_order_relaxed) != State::Idle,
			.pending = recorder.state.load(std::memory_order_relaxed) == State::Pending,
			.full = recorder.full,
			.frames = recorder.frames.size(),
			.presentThreadId = recorder.presentThreadId,
			.error = recorder.error };
		page.qpcFrequency = recorder.qpcFrequency;
		page.offset = std::min(offset, recorder.frames.size());
		const auto end = page.offset + std::min(limit, MaxReadPage);
		page.frames.assign(recorder.frames.begin() + page.offset, recorder.frames.begin() + std::min(end, recorder.frames.size()));
		if (recorder.first.qpcValid && recorder.last.qpcValid && recorder.last.qpc > recorder.first.qpc &&
			recorder.last.tsc >= recorder.first.tsc && page.qpcFrequency > 0) {
			page.estimatedTscHz = static_cast<double>(recorder.last.tsc - recorder.first.tsc) *
			                      static_cast<double>(page.qpcFrequency) / static_cast<double>(recorder.last.qpc - recorder.first.qpc);
		}
		return page;
	}

	void OnPresentEnd(std::uint32_t gameFrame, bool presentSucceeded) noexcept
	{
		auto& recorder = Get();
		if (recorder.state.load(std::memory_order_acquire) == State::Idle)
			return;
		std::scoped_lock lock(recorder.mutex);
		try {
			const auto state = recorder.state.load(std::memory_order_relaxed);
			if (state == State::Idle)
				return;
			const Sample sample = TakeSample();
			if (!sample.qpcValid) {
				recorder.error = "performance counter unavailable";
				recorder.state.store(State::Idle, std::memory_order_release);
				return;
			}
			if (state == State::Pending) {
				recorder.first = recorder.last = sample;
				recorder.presentThreadId = sample.threadId;
				recorder.state.store(State::Recording, std::memory_order_release);
				return;
			}
			if (sample.qpc <= recorder.last.qpc) {
				recorder.error = "performance counter did not advance";
				recorder.state.store(State::Idle, std::memory_order_release);
				return;
			}
			Frame frame;
			frame.ordinal = recorder.frames.size();
			frame.gameFrame = gameFrame;
			frame.presentThreadId = sample.threadId;
			frame.observedCompositorFrame = ObservedCompositorFrame();
			frame.presentSucceeded = presentSucceeded;
			frame.frameGeneration = globals::features::upscaling.IsFrameGenerationActive();
			frame.qpc = sample.qpc;
			frame.qpcDelta = sample.qpc - recorder.last.qpc;
			frame.tsc = sample.tsc;
			if (sample.tsc >= recorder.last.tsc)
				frame.tscDelta = sample.tsc - recorder.last.tsc;
			if (sample.threadId == recorder.last.threadId && sample.threadCyclesValid && recorder.last.threadCyclesValid &&
				sample.threadCycles >= recorder.last.threadCycles)
				frame.threadCycleDelta = sample.threadCycles - recorder.last.threadCycles;
			if (sample.processCyclesValid && recorder.last.processCyclesValid && sample.processCycles >= recorder.last.processCycles)
				frame.processCycleDelta = sample.processCycles - recorder.last.processCycles;
			recorder.frames.push_back(frame);
			recorder.last = sample;
			if (recorder.frames.size() == MaxFrames) {
				recorder.full = true;
				recorder.state.store(State::Idle, std::memory_order_release);
			}
		} catch (...) {
			recorder.error = "frame sampling failed";
			recorder.state.store(State::Idle, std::memory_order_release);
		}
	}
}

#endif
