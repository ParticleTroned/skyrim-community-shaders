#pragma once

#include "GrassPolicy.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace GrassCapturePreparation
{
	inline constexpr size_t kMaxEntries = 64;
	inline constexpr size_t kMaxPendingShapes = 128;
	inline constexpr uint32_t kSnapshotBytesPerFrame = 1024 * 1024;
	inline constexpr uint32_t kGroupVisitsPerFrame = 128;
	inline constexpr uint64_t kMaxBytes = 8ull * 1024 * 1024;
	inline constexpr uint32_t kExpireFrames = 120;

	/** @brief Compare native identities only; worker code never dereferences these addresses. */
	struct Key
	{
		uintptr_t lifetime, group, cpuData, gpuBuffer;
		uint64_t generation;
		uint32_t index, count;
		bool operator==(const Key&) const = default;
		/** @brief Native upload may consume CPU storage and create the first GPU buffer without changing records. */
		bool Matches(const Key& live) const
		{
			return lifetime == live.lifetime && generation == live.generation && group == live.group && index == live.index && count == live.count &&
			       (live.cpuData || live.gpuBuffer) && (!live.cpuData || cpuData == live.cpuData) && (!gpuBuffer || gpuBuffer == live.gpuBuffer);
		}
	};

	enum class Status
	{
		Missing,
		Pending,
		Ready
	};

	/** @brief Own bounded immutable grass snapshots, prioritizing visible demand without waiting for it. */
	template <class Result, uint32_t OutputStride>
	class Queue
	{
	public:
		using Prepare = Result (*)(std::span<const uint8_t>, std::stop_token);
		struct Lookup
		{
			Status status = Status::Missing;
			std::shared_ptr<const std::vector<uint8_t>> bytes;
			std::shared_ptr<const Result> result;
		};
		explicit Queue(Prepare prepare) : prepare(prepare) {}
		~Queue()
		{
			worker.request_stop();
			wake.notify_all();
			if (worker.joinable())
				worker.join();
		}
		Queue(const Queue&) = delete;
		Queue& operator=(const Queue&) = delete;

		/** @brief Copy only admitted snapshots; reserve input and worst-case compact output together. */
		bool Submit(Key key, std::span<const uint8_t> bytes, uint32_t frame, std::function<bool()> current)
		{
			if (bytes.empty() || bytes.size() > kSnapshotBytesPerFrame ||
				bytes.size() != uint64_t(key.count) * GrassPolicy::kRecordBytes)
				return false;
			std::scoped_lock lock(mutex);
			if (failure || !current())
				return false;
			PruneLocked(frame);
			for (const auto& entry : entries)
				if (entry->key.Matches(key) && !entry->cancelled)
					return true;
			for (const auto& entry : entries)
				if (entry->key.lifetime == key.lifetime && entry->key.index == key.index)
					Cancel(*entry);
			EraseCancelledLocked();
			const uint64_t charge = bytes.size() + uint64_t(key.count) * OutputStride;
			if (entries.size() >= kMaxEntries || charge > kMaxBytes - chargedBytes)
				return false;
			auto entry = std::make_shared<Entry>();
			entry->key = key;
			entry->frame = frame;
			entry->charge = charge;
			entry->current = std::move(current);
			entry->bytes = std::make_shared<const std::vector<uint8_t>>(bytes.begin(), bytes.end());
			entries.push_back(entry);
			chargedBytes += charge;
			occupied.store(true, std::memory_order_relaxed);
			try {
				if (!worker.joinable())
					worker = std::jthread([this](std::stop_token stop) { Run(stop); });
			} catch (...) {
				FailLocked(std::current_exception());
				throw;
			}
			wake.notify_one();
			return true;
		}

		/** @brief Promote demanded work; pending results never block the visibility caller. */
		Lookup Find(const Key& key, bool visible = true)
		{
			if (!occupied.load(std::memory_order_relaxed))
				return {};
			std::scoped_lock lock(mutex);
			if (failure)
				return {};
			for (const auto& entry : entries) {
				if (!entry->key.Matches(key) || entry->cancelled || !entry->current())
					continue;
				entry->visible |= visible;
				return entry->result ? Lookup{ Status::Ready, entry->bytes, entry->result } : Lookup{ Status::Pending, {}, {} };
			}
			return {};
		}

		/** @brief Release obsolete or consumed snapshots without waiting for an active worker. */
		void Prune(uint32_t frame)
		{
			if (!occupied.load(std::memory_order_relaxed))
				return;
			std::scoped_lock lock(mutex);
			PruneLocked(frame);
		}
		void Forget(uintptr_t lifetime)
		{
			if (!occupied.load(std::memory_order_relaxed))
				return;
			std::scoped_lock lock(mutex);
			for (const auto& entry : entries)
				if (entry->key.lifetime == lifetime)
					Cancel(*entry);
			EraseCancelledLocked();
		}
		void Clear()
		{
			if (!occupied.load(std::memory_order_relaxed))
				return;
			std::scoped_lock lock(mutex);
			for (const auto& entry : entries)
				Cancel(*entry);
			EraseCancelledLocked();
		}
		/** @brief Return a latched worker failure once; subsequent submissions retain synchronous fallback. */
		std::exception_ptr TakeFailure()
		{
			if (!failurePending.load(std::memory_order_acquire))
				return {};
			std::scoped_lock lock(mutex);
			failurePending.store(false, std::memory_order_relaxed);
			return std::exchange(unreportedFailure, {});
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		struct Snapshot
		{
			uint64_t pending = 0, ready = 0, reservedBytes = 0;
			bool failed = false;
		};
		/** @brief Report owned CPU preparation only; ready does not imply GPU residency. */
		Snapshot GetSnapshot()
		{
			std::scoped_lock lock(mutex);
			Snapshot result{ 0, 0, chargedBytes, bool(failure) };
			for (const auto& entry : entries) {
				if (entry->cancelled)
					continue;
				if (entry->result)
					++result.ready;
				else
					++result.pending;
			}
			return result;
		}
#endif

	private:
		struct Entry
		{
			Key key{};
			uint32_t frame = 0;
			uint64_t charge = 0;
			bool visible = false, running = false, cancelled = false;
			std::stop_source cancellation;
			std::function<bool()> current;
			std::shared_ptr<const std::vector<uint8_t>> bytes;
			std::shared_ptr<const Result> result;
		};
		static void Cancel(Entry& entry)
		{
			entry.cancelled = true;
			entry.cancellation.request_stop();
		}
		void EraseCancelledLocked()
		{
			std::erase_if(entries, [&](const auto& entry) {
				if (!entry->cancelled || entry->running)
					return false;
				chargedBytes -= entry->charge;
				return true;
			});
			occupied.store(!entries.empty(), std::memory_order_relaxed);
		}
		void PruneLocked(uint32_t frame)
		{
			for (const auto& entry : entries) {
				const uint32_t age = frame - entry->frame;
				// Delayed callers may carry an older frame; only expire a forward interval.
				if (!entry->current() || (age >= kExpireFrames && age < (1u << 31)))
					Cancel(*entry);
			}
			EraseCancelledLocked();
		}
		void FailLocked(std::exception_ptr reason)
		{
			failure = unreportedFailure = reason;
			failurePending.store(true, std::memory_order_release);
			for (const auto& entry : entries) {
				entry->running = false;
				Cancel(*entry);
			}
			EraseCancelledLocked();
		}
		void Run(std::stop_token stop) noexcept
		try {
			std::unique_lock lock(mutex);
			while (!stop.stop_requested()) {
				std::shared_ptr<Entry> next;
				wake.wait(lock, stop, [&] {
					for (const auto& entry : entries) {
						if (entry->cancelled || entry->result || entry->running)
							continue;
						if (!entry->current()) {
							Cancel(*entry);
							continue;
						}
						if (!next || (!next->visible && entry->visible))
							next = entry;
					}
					EraseCancelledLocked();
					return bool(next);
				});
				if (stop.stop_requested())
					break;
				next->running = true;
				lock.unlock();
				std::stop_callback shutdown(stop, [&] { next->cancellation.request_stop(); });
				auto result = std::make_shared<const Result>(prepare(*next->bytes, next->cancellation.get_token()));
				lock.lock();
				next->running = false;
				if (!stop.stop_requested() && !next->cancelled && next->current())
					next->result = std::move(result);
				else
					Cancel(*next);
				EraseCancelledLocked();
			}
		} catch (...) {
			std::scoped_lock lock(mutex);
			FailLocked(std::current_exception());
		}

		Prepare prepare;
		std::mutex mutex;
		std::condition_variable_any wake;
		std::vector<std::shared_ptr<Entry>> entries;
		uint64_t chargedBytes = 0;
		std::exception_ptr failure, unreportedFailure;
		std::atomic_bool occupied{ false }, failurePending{ false };
		std::jthread worker;
	};
}
