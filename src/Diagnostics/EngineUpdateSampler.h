#pragma once

#include "Diagnostics/ThreadCpuSnapshot.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>

namespace CSX::ProfilerRecording
{
	struct EngineUpdateSample
	{
		std::int64_t start = 0, end = 0;
		std::uint32_t startFrame = 0, endFrame = 0, thread = 0;
		ThreadCpuSnapshot cpuStart, cpuEnd;
	};

	/** Classifies an interval using bounded, observed frame-context transitions. */
	class EngineEligibility
	{
	public:
		void Reset() noexcept { head = size = 0; }
		void Observe(std::int64_t qpc, bool eligible) noexcept
		{
			if (qpc <= 0)
				return;
			if (size && qpc <= points[(head + size - 1) % points.size()].qpc) {
				Reset();
			}
			if (size == points.size()) {
				head = (head + 1) % points.size();
				--size;
			}
			points[(head + size++) % points.size()] = { qpc, eligible };
		}
		std::optional<bool> Eligible(std::int64_t start, std::int64_t end) const noexcept
		{
			if (!size || start <= 0 || end < start || start < points[head].qpc || end > points[(head + size - 1) % points.size()].qpc)
				return std::nullopt;
			bool state = false, found = false;
			for (std::size_t i = 0; i < size; ++i) {
				const auto& point = points[(head + i) % points.size()];
				if (point.qpc <= start) {
					state = point.eligible;
					found = true;
				} else if (point.qpc <= end && !point.eligible) {
					return false;
				} else if (point.qpc > end) {
					break;
				}
			}
			return found ? std::optional<bool>(state) : std::nullopt;
		}

	private:
		struct Point
		{
			std::int64_t qpc = 0;
			bool eligible = false;
		};
		std::array<Point, 256> points{};
		std::size_t head = 0, size = 0;
	};

	/** Bounded, nonblocking producer for completed main-update wall intervals. */
	class EngineUpdateSampler
	{
	public:
		struct Token
		{
			std::uint64_t generation = 0;
			std::int64_t start = 0;
			std::uint32_t frame = 0, thread = 0;
			ThreadCpuSnapshot cpu;
		};
		static constexpr std::size_t kCapacity = 256;
		void Start(bool enabled = true, bool detailed = false)
		{
			std::lock_guard lock(mutex);
			head = size = 0;
			if (++generation == 0)
				++generation;
			losses.store(static_cast<std::uint64_t>(generation) << 32, std::memory_order_release);
			accountingGeneration.store(enabled && detailed ? generation : 0, std::memory_order_release);
			active.store(enabled ? generation : 0, std::memory_order_release);
		}
		void Stop() noexcept { active.store(0, std::memory_order_release); }
		std::uint64_t Generation() const noexcept { return active.load(std::memory_order_acquire); }
		bool WantsCpuAccounting(uint64_t tokenGeneration) const noexcept { return tokenGeneration && tokenGeneration == Generation() && accountingGeneration.load(std::memory_order_acquire) == tokenGeneration; }
		void Complete(Token token, std::int64_t end, std::uint32_t frame, ThreadCpuSnapshot cpuEnd = {}) noexcept
		{
			if (!token.generation || token.generation != Generation() || token.start <= 0 || end <= token.start)
				return;
			try {
				std::unique_lock lock(mutex, std::try_to_lock);
				if (!lock.owns_lock()) {
					RecordLoss(token.generation);
					return;
				}
				if (token.generation != Generation())
					return;
				if (size == kCapacity) {
					RecordLoss(token.generation);
					return;
				}
				items[(head + size++) % kCapacity] = { token.start, end, token.frame, frame, token.thread, token.cpu, cpuEnd };
			} catch (...) {
				RecordLoss(token.generation);
			}
		}
		std::size_t Drain(std::array<EngineUpdateSample, kCapacity>& output,
			std::int64_t completedBy = std::numeric_limits<std::int64_t>::max()) noexcept
		{
			try {
				std::unique_lock lock(mutex, std::try_to_lock);
				if (!lock.owns_lock())
					return 0;
				return DrainLocked(output, completedBy);
			} catch (...) {
				RecordLoss(Generation());
				return 0;
			}
		}
		std::size_t DrainFinal(std::array<EngineUpdateSample, kCapacity>& output)
		{
			std::lock_guard lock(mutex);
			return DrainLocked(output, std::numeric_limits<std::int64_t>::max());
		}
		std::uint64_t Lost() const noexcept { return static_cast<std::uint32_t>(losses.load(std::memory_order_relaxed)); }

	private:
		std::size_t DrainLocked(std::array<EngineUpdateSample, kCapacity>& output, std::int64_t completedBy) noexcept
		{
			std::size_t drained = 0, retained = 0;
			for (std::size_t i = 0; i < size; ++i) {
				const auto sample = items[(head + i) % kCapacity];
				if (sample.end <= completedBy)
					output[drained++] = sample;
				else
					items[(head + retained++) % kCapacity] = sample;
			}
			size = retained;
			return drained;
		}
		void RecordLoss(std::uint64_t tokenGeneration) noexcept
		{
			auto state = losses.load(std::memory_order_relaxed);
			while (tokenGeneration && (state >> 32) == tokenGeneration && static_cast<std::uint32_t>(state) != std::numeric_limits<std::uint32_t>::max() &&
				   !losses.compare_exchange_weak(state, state + 1, std::memory_order_relaxed)) {
			}
		}
		std::mutex mutex;
		std::array<EngineUpdateSample, kCapacity> items{};
		std::size_t head = 0, size = 0;
		std::uint32_t generation = 0;
		std::atomic<std::uint64_t> active{ 0 }, losses{ 0 }, accountingGeneration{ 0 };
	};

	// Constant initialization keeps the disabled main-update hook free of lazy-init guards.
	inline constinit EngineUpdateSampler engineUpdateSampler;

	inline EngineUpdateSampler& GetEngineUpdateSampler() noexcept
	{
		return engineUpdateSampler;
	}
}
