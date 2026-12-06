#pragma once

#ifdef TRACY_SUPPORT
#	include "TextureData.h"
#	include <Tracy/Tracy.hpp>
#	include <algorithm>
#	include <cstdint>
#	include <limits>
#	include <mutex>
#	include <optional>

namespace StreamingTextures::TracyDiagnostics
{
	/** First observed required detail is separate from optional refill age. */
	struct DetailWait
	{
		std::optional<std::uint64_t> requiredSince, eligibleSince;
		std::uint32_t demandedDrop = UINT32_MAX;
		bool Observe(bool required, std::uint32_t demanded, std::optional<bool> eligible, std::uint64_t now)
		{
			const auto previous = *this;
			if (!required) {
				requiredSince.reset();
				eligibleSince.reset();
			} else {
				if (!requiredSince)
					requiredSince = now;
				if (eligible == false)
					eligibleSince.reset();
				else if (eligible == true && !eligibleSince)
					eligibleSince = now;
			}
			demandedDrop = demanded;
			return previous.requiredSince != requiredSince || previous.eligibleSince != eligibleSince ||
			       ((previous.requiredSince || requiredSince) && previous.demandedDrop != demandedDrop);
		}
	};

	enum class Gate
	{
		Transfer,
		UploadFence,
		Inventory,
		Publication,
		RetirementFence,
		RetirementBudget,
		DemandRejected
	};
	/** Deduplicate wait transitions without making or accelerating GPU queries. */
	struct Progress
	{
		std::optional<Gate> gate;
		bool submitted = false, uploadReady = false, retirementReady = false;
	};

	struct Snapshot
	{
		std::uint64_t readBufferBytes = 0, pixelBytes = 0, peakPayloadBytes = 0;
		std::uint64_t sourceBytes = 0, uploadedBytes = 0, copiedBytes = 0;
	};
	enum class PayloadKind
	{
		ReadBuffer,
		Pixels
	};
	namespace detail
	{
		struct State
		{
			std::mutex mutex;
			Snapshot totals;
			std::uint64_t nextRequest = 1;
		};
		inline State& Get()
		{
			// Shared pixels can outlive feature singletons during DLL shutdown.
			static auto* state = new State;
			return *state;
		}
		inline void PublishPayload(const Snapshot& totals)
		{
			TracyPlot("TextureStreaming::LiveReadBufferBytes", static_cast<std::int64_t>(totals.readBufferBytes));
			TracyPlot("TextureStreaming::LivePixelBytes", static_cast<std::int64_t>(totals.pixelBytes));
			TracyPlot("TextureStreaming::LivePayloadBytes", static_cast<std::int64_t>(totals.readBufferBytes + totals.pixelBytes));
			TracyPlot("TextureStreaming::LifetimePeakPayloadBytes", static_cast<std::int64_t>(totals.peakPayloadBytes));
		}
	}

	/** Snapshot live payload ownership independently of indexed cache entries. */
	inline Snapshot GetSnapshot()
	{
		auto& state = detail::Get();
		std::scoped_lock lock(state.mutex);
		detail::PublishPayload(state.totals);
		TracyPlot("TextureStreaming::SourceBytesRead", static_cast<std::int64_t>(state.totals.sourceBytes));
		TracyPlot("TextureStreaming::UploadedBytes", static_cast<std::int64_t>(state.totals.uploadedBytes));
		TracyPlot("TextureStreaming::CopiedBytes", static_cast<std::int64_t>(state.totals.copiedBytes));
		return state.totals;
	}

	/** Return a process-local correlation ID; zero disables correlation after exhaustion. */
	inline std::uint64_t NextRequest()
	{
		auto& state = detail::Get();
		std::scoped_lock lock(state.mutex);
		return state.nextRequest == std::numeric_limits<std::uint64_t>::max() ? 0 : state.nextRequest++;
	}

	/** Count completed resource-namespace reads, rather than physical disk traffic. */
	inline void SourceRead(std::uint64_t bytes)
	{
		auto& state = detail::Get();
		std::scoped_lock lock(state.mutex);
		state.totals.sourceBytes += bytes;
		TracyPlot("TextureStreaming::SourceBytesRead", static_cast<std::int64_t>(state.totals.sourceBytes));
	}

	/** Count bytes in issued transfer commands independently of the per-frame allowance. */
	inline void Transfer(bool copy, std::uint64_t bytes)
	{
		auto& state = detail::Get();
		std::scoped_lock lock(state.mutex);
		auto& total = copy ? state.totals.copiedBytes : state.totals.uploadedBytes;
		total += bytes;
		if (copy)
			TracyPlot("TextureStreaming::CopiedBytes", static_cast<std::int64_t>(total));
		else
			TracyPlot("TextureStreaming::UploadedBytes", static_cast<std::int64_t>(total));
	}

	/** Retain accounting until the buffer's final owner releases it, including exceptional exits. */
	class PayloadAllocation
	{
	public:
		PayloadAllocation(std::uint64_t a_size, PayloadKind kind) : size(a_size), pixels(kind == PayloadKind::Pixels)
		{
			auto& state = detail::Get();
			std::scoped_lock lock(state.mutex);
			(pixels ? state.totals.pixelBytes : state.totals.readBufferBytes) += size;
			state.totals.peakPayloadBytes = std::max(state.totals.peakPayloadBytes, state.totals.pixelBytes + state.totals.readBufferBytes);
			detail::PublishPayload(state.totals);
		}
		~PayloadAllocation()
		{
			auto& state = detail::Get();
			std::scoped_lock lock(state.mutex);
			(pixels ? state.totals.pixelBytes : state.totals.readBufferBytes) -= size;
			detail::PublishPayload(state.totals);
		}
		PayloadAllocation(const PayloadAllocation&) = delete;
		PayloadAllocation& operator=(const PayloadAllocation&) = delete;

	private:
		std::uint64_t size;
		bool pixels;
	};

	/** Preserve ScratchImage's shared ownership while measuring retained pixel memory. */
	class Pixels final : public DirectX::ScratchImage
	{
	public:
		/** Register the resulting allocation once, including a failed loader's retained pixels. */
		void Track()
		{
			if (!allocation && GetPixelsSize())
				allocation.emplace(GetPixelsSize(), PayloadKind::Pixels);
		}

	private:
		std::optional<PayloadAllocation> allocation;
	};
}
#endif
