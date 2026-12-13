#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace CSX::ProfilerRecording
{
	/** Capture-gated owner-thread observations published with engine-frame and generation identity. */
	template <class Frame>
	struct FrameDetailBuffer
	{
		static inline std::atomic_bool enabled{};
		static inline std::atomic_uint64_t generation{}, otherThreads{}, publicationFailures{};
		static inline std::atomic<const void*> owner{};
		static inline std::atomic<std::shared_ptr<const Frame>> published;
		static inline thread_local unsigned char threadTag;

		/** The profiler owns admission; disabling immediately revokes all readers and clears stale output. */
		static inline void SetEnabled(bool value) noexcept
		{
			if (value) {
				owner.store(&threadTag, std::memory_order_release);
				if (!enabled.load(std::memory_order_relaxed)) {
					generation.fetch_add(1, std::memory_order_relaxed);
					otherThreads.store(0, std::memory_order_relaxed);
					enabled.store(true, std::memory_order_release);
				}
			} else if (enabled.load(std::memory_order_acquire) && enabled.exchange(false, std::memory_order_acq_rel)) {
				published.store({}, std::memory_order_release);
			}
		}
		[[nodiscard]] static inline bool Enabled() noexcept { return enabled.load(std::memory_order_acquire); }
		/** No TLS, counters or buffers are touched by inactive admission. */
		static inline Frame* Current(std::uint32_t frame) noexcept
		{
			if (!Enabled())
				return nullptr;
			if (owner.load(std::memory_order_acquire) != &threadTag) {
				otherThreads.fetch_add(1, std::memory_order_relaxed);
				return nullptr;
			}
			static thread_local Frame pending;
			const auto epoch = generation.load(std::memory_order_relaxed);
			if (pending.frame != frame || pending.generation != epoch)
				pending = { .frame = frame, .generation = epoch };
			return &pending;
		}
		/** Publish before the recorder's matching frame boundary; failures leave an explicit data gap. */
		static inline void Publish(std::uint32_t frame) noexcept
		{
			if (auto* current = Current(frame)) {
				try {
					current->otherThreadObservations = otherThreads.exchange(0, std::memory_order_relaxed);
					auto copy = std::make_shared<const Frame>(*current);
					published.store(std::move(copy), std::memory_order_release);
				} catch (...) {
					publicationFailures.fetch_add(1, std::memory_order_relaxed);
					published.store({}, std::memory_order_release);
				}
			}
		}
		/** Published values own no engine pointers and retain their original frame and capture generation. */
		static inline std::shared_ptr<const Frame> Latest() noexcept
		{
			if (!Enabled())
				return {};
			auto result = published.load(std::memory_order_acquire);
			return result && result->generation == generation.load(std::memory_order_acquire) && Enabled() ? result : nullptr;
		}
	};
}
