#pragma once

#include "Diagnostics/FrameDetailBuffer.h"
#include <array>
#include <chrono>
#include <optional>

namespace NeuralRendering
{
	class ExecutionEvidence;
}

namespace CSX::ProfilerRecording::RuntimeDetail
{
	inline constexpr std::size_t kMaximumExecutions = 8, kMaximumShadowUploads = 4;
	enum class ShadowPhase : std::size_t
	{
		Map,
		Copy,
		Unmap,
		Bind,
		Count
	};
	inline constexpr std::array ShadowPhaseNames{ "map", "copy", "unmap", "bind" };
	struct ShadowUpload
	{
		std::uint32_t bytes{};
		std::optional<std::int32_t> mapResult;
		bool completed = false;
		std::array<std::optional<double>, static_cast<std::size_t>(ShadowPhase::Count)> cpuMs{};
	};
	struct Frame
	{
		std::uint32_t frame{};
		std::uint64_t generation{}, otherThreadObservations{};
		std::uint32_t executionCount{}, omittedExecutions{}, allocationFailures{}, shadowUploadCount{}, omittedShadowUploads{};
		std::array<std::shared_ptr<NeuralRendering::ExecutionEvidence>, kMaximumExecutions> executions{};
		std::array<ShadowUpload, kMaximumShadowUploads> shadowUploads{};
	};
	using Buffer = FrameDetailBuffer<Frame>;
	inline std::atomic_bool sessionActive{};
	/** Attachment grants collection; stop revokes it independently of a stale frame latch. */
	inline void Start() noexcept
	{
		Buffer::SetEnabled(false);
		sessionActive.store(true, std::memory_order_release);
	}
	inline void Stop() noexcept
	{
		sessionActive.store(false, std::memory_order_release);
		Buffer::SetEnabled(false);
	}
	inline void SetEnabled(bool enabled) noexcept { Buffer::SetEnabled(enabled && sessionActive.load(std::memory_order_acquire)); }
	inline bool Enabled() noexcept { return Buffer::Enabled() && sessionActive.load(std::memory_order_acquire); }
	inline Frame* Current(std::uint32_t frame) noexcept { return Enabled() ? Buffer::Current(frame) : nullptr; }
	inline void Publish(std::uint32_t frame) noexcept
	{
		if (Enabled())
			Buffer::Publish(frame);
	}
	inline std::shared_ptr<const Frame> Latest() noexcept { return Enabled() ? Buffer::Latest() : nullptr; }

	/** Null destinations perform no clock reads; a phase includes throwing driver calls. */
	class CpuPhaseTimer
	{
		using Clock = std::chrono::steady_clock;
		std::optional<double>* result;
		Clock::time_point start;

	public:
		explicit CpuPhaseTimer(std::optional<double>* destination) noexcept : result(destination), start(result ? Clock::now() : Clock::time_point{}) {}
		~CpuPhaseTimer()
		{
			if (result)
				*result = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
		}
		CpuPhaseTimer(const CpuPhaseTimer&) = delete;
		CpuPhaseTimer& operator=(const CpuPhaseTimer&) = delete;
	};

	/** The inactive specialization compiles out phase clocks and record access. */
	template <bool Detailed>
	class ShadowUploadProbe
	{
		ShadowUpload* observation = nullptr;

	public:
		ShadowUploadProbe(std::uint32_t frame, std::uint32_t bytes) noexcept
		{
			if constexpr (Detailed) {
				if (auto* pending = Current(frame)) {
					if (pending->shadowUploadCount < pending->shadowUploads.size()) {
						observation = &pending->shadowUploads[pending->shadowUploadCount++];
						observation->bytes = bytes;
					} else
						++pending->omittedShadowUploads;
				}
			}
		}
		template <class Function>
		decltype(auto) Measure(ShadowPhase phase, Function&& function)
		{
			if constexpr (Detailed) {
				CpuPhaseTimer timer(observation ? &observation->cpuMs[static_cast<std::size_t>(phase)] : nullptr);
				return std::forward<Function>(function)();
			} else
				return std::forward<Function>(function)();
		}
		void Mapped(std::int32_t result) noexcept
		{
			if constexpr (Detailed)
				if (observation)
					observation->mapResult = result;
		}
		void Finish() noexcept
		{
			if constexpr (Detailed)
				if (observation)
					observation->completed = true;
		}
	};
}
