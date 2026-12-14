#pragma once

#include "Diagnostics/InitialBatchesDetail.h"
#include "Diagnostics/ThreadCpuSnapshotRuntime.h"
#include <exception>

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	/** Root-only accounting and correlation, constructed only during detailed recording. */
	class RootScope
	{
	public:
		RootScope(uint32_t frame, uint32_t first, uint32_t last, uint32_t flags, int group, bool vr) noexcept :
			capture(Buffer::Begin(frame)), activation(nullptr), exceptions(std::uncaught_exceptions())
		{
			if (!capture)
				return;
			capture->firstTechnique = first;
			capture->lastTechnique = last;
			capture->renderFlags = flags;
			capture->geometryGroup = group;
			capture->batchHookAvailable = vr;
			capture->process = GetCurrentProcessId();
			capture->thread = GetCurrentThreadId();
			LARGE_INTEGER frequency{};
			QueryPerformanceFrequency(&frequency);
			capture->frequency = frequency.QuadPart;
			capture->clock = []() noexcept {
				LARGE_INTEGER time{};
				QueryPerformanceCounter(&time);
				return time.QuadPart;
			};
			capture->start = capture->clock();
			capture->cpuStart = ReadThreadCpuSnapshot();
			activation.Set(capture.get());
		}
		~RootScope()
		{
			if (!capture)
				return;
			activation.Set(nullptr);
			capture->collectionComplete = WorldDetail::IsActiveOnOwnerThread() && capture->generation == WorldDetail::generation.load(std::memory_order_relaxed);
			capture->cpuEnd = ReadThreadCpuSnapshot();
			capture->end = capture->clock();
			capture->completed = std::uncaught_exceptions() == exceptions;
			capture->finished = true;
		}
		RootScope(const RootScope&) = delete;
		RootScope& operator=(const RootScope&) = delete;

	private:
		std::shared_ptr<Capture> capture;
		Activation activation;
		int exceptions;
	};
}
