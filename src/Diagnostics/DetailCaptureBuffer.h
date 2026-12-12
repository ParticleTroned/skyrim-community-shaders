#pragma once

#include "Diagnostics/WorldDetail.h"
#include <array>
#include <cstddef>
#include <memory>
#include <utility>

namespace CSX::ProfilerRecording
{
	/** Bounded owner-thread metadata, transferred once at its engine-frame boundary. */
	template <class Capture, size_t Capacity>
	struct DetailCaptureBuffer
	{
		struct Frame
		{
			uint32_t frame = 0, count = 0, attempted = 0, omitted = 0, allocationFailures = 0;
			uint64_t generation = 0;
			std::array<std::shared_ptr<Capture>, Capacity> captures{};
		};
		static std::shared_ptr<Capture> Begin(uint32_t frame) noexcept
		{
			if (!WorldDetail::IsActiveOnOwnerThread())
				return {};
			auto& pending = Prepare(frame);
			if (pending.attempted == Capacity) {
				++pending.omitted;
				return {};
			}
			const auto ordinal = pending.attempted++;
			try {
				auto capture = std::make_shared<Capture>();
				capture->frame = frame;
				capture->ordinal = ordinal;
				pending.captures[pending.count++] = capture;
				return capture;
			} catch (...) {
				++pending.allocationFailures;
				return {};
			}
		}
		static Frame Take(uint32_t frame) noexcept
		{
			if (!WorldDetail::IsActiveOnOwnerThread())
				return {};
			return std::exchange(Prepare(frame), Frame{});
		}

	private:
		static Frame& Prepare(uint32_t frame) noexcept
		{
			// No TLS construction or destructor registration before an enabled owner enters.
			static thread_local Frame pending;
			const auto generation = WorldDetail::generation.load(std::memory_order_relaxed);
			if (pending.frame != frame || pending.generation != generation)
				pending = { .frame = frame, .generation = generation };
			return pending;
		}
	};
}
