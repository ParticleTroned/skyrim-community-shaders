#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace CSX::ProfilerRecording::CullingDetail
{
	inline constexpr std::size_t MaximumNativeBatches = 12;
	enum class NativeStage : std::uint8_t
	{
		Submitted,
		Readback,
		Retained,
		Final
	};
	constexpr const char* StageName(NativeStage stage) noexcept
	{
		switch (stage) {
		case NativeStage::Submitted:
			return "submitted";
		case NativeStage::Readback:
			return "readback";
		case NativeStage::Retained:
			return "retained";
		case NativeStage::Final:
			return "final";
		}
		return "unknown";
	}
	struct NativeBatch
	{
		NativeStage stage{};
		std::uint64_t culler{}, sequence{}, results{}, transforms{};
		std::uint32_t count{}, capacity{}, selector{}, hidden{}, visible{}, producerFrame{};
		bool valid = false, producerKnown = false, balanced = false, uploaded = false;
	};
	struct Frame
	{
		std::uint32_t frame{}, nativeCount{}, nativeOmitted{};
		std::uint64_t generation{}, otherThreadObservations{};
		std::array<NativeBatch, MaximumNativeBatches> native{};
	};
	inline std::atomic_bool enabled{};
	inline std::atomic_uint64_t generation{}, otherThreads{}, publicationFailures{};
	inline std::atomic<const void*> owner{};
	inline std::atomic<std::shared_ptr<const Frame>> published;
	inline thread_local unsigned char threadTag;

	/** The profiler owns admission; disabling immediately revokes all readers and clears stale output. */
	inline void SetEnabled(bool value) noexcept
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
	[[nodiscard]] inline bool Enabled() noexcept { return enabled.load(std::memory_order_acquire); }
	/** No TLS, counters or buffers are touched by inactive admission. */
	inline Frame* Current(std::uint32_t frame) noexcept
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
	inline void RecordNative(Frame& frame, NativeBatch batch) noexcept
	{
		if (frame.nativeCount < frame.native.size())
			frame.native[frame.nativeCount++] = batch;
		else
			++frame.nativeOmitted;
	}
	/** Publish before the recorder's matching frame boundary; failures leave an explicit data gap. */
	inline void Publish(std::uint32_t frame) noexcept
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
	inline std::shared_ptr<const Frame> Latest() noexcept
	{
		if (!Enabled())
			return {};
		auto result = published.load(std::memory_order_acquire);
		return result && result->generation == generation.load(std::memory_order_acquire) && Enabled() ? result : nullptr;
	}
}
