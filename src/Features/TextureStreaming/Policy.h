#pragma once

#include "Utils/Finite.h"
#include "Utils/TextureMemoryPolicy.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace TextureStreamingPolicy
{
	constexpr std::uint64_t MiB = 1024ull * 1024;
	// Covers a full 16K mip chain in the largest supported (64-bit) pixel format.
	constexpr std::uint64_t MaximumPayloadBytes = 3 * 1024 * MiB;
	constexpr std::uint32_t MaximumTextureEdge = 16384;
	constexpr std::uint64_t RestorationCacheBytes = 512 * MiB;
	constexpr std::uint32_t MaximumRestorationCacheMiB = 16384;
	constexpr std::uint32_t MinimumReducedTextures = 0, DefaultReducedTextures = 0, MaximumReducedTextures = 16384;
	constexpr std::uint64_t InventoryTrackingBytes = 256 * MiB;
	/** Zero lets bounded inventory and work budgets govern new reductions. */
	inline bool ReductionAdmissionFull(std::size_t reduced, std::size_t pending, std::size_t limit) noexcept
	{
		return limit && (reduced >= limit || pending >= limit - reduced);
	}
	// Priority ranking stays bounded independently of the residency admission limit.
	constexpr std::uint32_t RestorationQueueCapacity = 512;
	constexpr std::uint64_t SystemMemoryReserveBytes = 512 * MiB;
	constexpr std::uint64_t CacheCommitReserveBytes = 256 * MiB;
	constexpr std::uint32_t MinimumEdge = 256;
	constexpr std::uint32_t MaximumDrop = 6;
	constexpr std::array MinimumSizeChoices{ 256u, 512u, 1024u, 2048u, 4096u };
	constexpr std::array MaximumSizeChoices{ 0u, 256u, 512u, 1024u, 2048u, 4096u, 8192u };
	constexpr double MovementHorizon = 512.0;
	constexpr std::uint64_t StableDemandMs = 3000;
	constexpr std::uint64_t HealthyWindowMs = 5000;
	constexpr std::uint64_t MaximumSampleAgeMs = 500;
	constexpr std::uint64_t AdmissionRetryMs = 1000, MaximumRestorationHoldMs = 30000;
	/** Severe observed pressure skips settling, never inventory, demand or allocation checks. */
	template <class Observation>
	inline bool ReductionSettled(std::uint64_t now, std::uint64_t stableSince, const Observation& memory,
		std::uint64_t reserve, bool conserving) noexcept
	{
		if (now < stableSince)
			return false;
		return now - stableSince >= StableDemandMs || (conserving && reserve && memory.Fresh(now) &&
														  Util::TextureMemoryPolicy::Headroom(memory.local.Budget, memory.local.CurrentUsage, memory.pendingBytes) <= reserve / 2);
	}
	constexpr double UrgentRestoreRatio = 2.0;
	/** Invalid projected demand must not authorize spending the preferred reserve. */
	inline bool UrgentRestore(bool required, bool preview, double ratio) noexcept
	{
		return required && (preview || (Util::IsFinite(ratio) && ratio >= UrgentRestoreRatio));
	}
	/** Memory deferrals are independent of source/resource failure backoff. */
	struct AdmissionRetry
	{
		std::uint64_t afterMs = 0, generation = 0, sequence = 0, headroom = 0;
		template <class Observation>
		void Block(std::uint64_t now, const Observation& memory) noexcept
		{
			afterMs = now + std::min(AdmissionRetryMs, UINT64_MAX - now);
			generation = memory.generation;
			sequence = memory.sequence;
			headroom = Util::TextureMemoryPolicy::Headroom(memory.local.Budget, memory.local.CurrentUsage, memory.pendingBytes);
		}
		/** Only a current observation with improved usable capacity can shorten the wait. */
		template <class Observation>
		[[nodiscard]] bool Ready(std::uint64_t now, const Observation& memory, bool earlyRestore, bool fits) const noexcept
		{
			return now >= afterMs || (earlyRestore && fits && memory.Fresh(now) && generation == memory.generation && sequence <= memory.sequence &&
										 Util::TextureMemoryPolicy::Headroom(memory.local.Budget, memory.local.CurrentUsage, memory.pendingBytes) > headroom);
		}
	};
	/** A successful restoration starts one bounded hold; cap reductions cannot renew or erase it. */
	struct RestorationHold
	{
		std::uint64_t restoredAtMs = 0;
		void Published(std::uint32_t previous, std::uint32_t current, std::uint64_t now) noexcept
		{
			if (current < previous)
				restoredAtMs = now;
		}
		template <class Observation>
		[[nodiscard]] std::uint32_t Limit(std::uint64_t now, const Observation& memory, std::uint64_t reserve, bool conserving,
			std::uint32_t current, std::uint32_t target, std::uint32_t capped) const noexcept
		{
			if (!restoredAtMs || now < restoredAtMs || target <= current || conserving || memory.priorityWork || !memory.Fresh(now))
				return target;
			const auto free = Util::TextureMemoryPolicy::Headroom(memory.local.Budget, memory.local.CurrentUsage, memory.pendingBytes);
			const auto available = free > memory.recoveryDemandBytes ? free - memory.recoveryDemandBytes : 0;
			const auto excess = available > reserve ? available - reserve : 0;
			const auto duration = std::min(excess, Util::TextureMemoryPolicy::RefillGapBytes) * MaximumRestorationHoldMs / Util::TextureMemoryPolicy::RefillGapBytes;
			return now - restoredAtMs < duration ? std::min(target, std::max(current, capped)) : target;
		}
	};

	struct Eye
	{
		double renderWidth = 0, renderHeight = 0;
		double outputWidth = 0, outputHeight = 0;
		double projectionX = 0, projectionY = 0;
		double distanceToBound = 0;
	};

	/** Projected-bound texture demand; model-resolution input is independent. */
	inline double RequiredEdge(const std::array<Eye, 2>& eyes, unsigned eyeCount, double worldDiameter, double mipBias)
	{
		const auto invalid = std::numeric_limits<double>::infinity();
		if (!eyeCount || eyeCount > eyes.size() || !std::isfinite(worldDiameter) || worldDiameter <= 0 ||
			!std::isfinite(mipBias) || std::abs(mipBias) > 16)
			return invalid;
		double demand = 0;
		for (unsigned i = 0; i < eyeCount; ++i) {
			const auto& e = eyes[i];
			for (double value : { e.renderWidth, e.renderHeight, e.outputWidth, e.outputHeight, e.projectionX, e.projectionY, e.distanceToBound })
				if (!std::isfinite(value) || value <= 0)
					return invalid;
			const double scale = std::exp2(std::max(0.0, -mipBias));
			const double width = std::max(e.outputWidth, e.renderWidth * scale);
			const double height = std::max(e.outputHeight, e.renderHeight * scale);
			// One extra mip covers camera motion, trilinear filtering and rounding.
			demand = std::max(demand, std::max(width * e.projectionX, height * e.projectionY) * worldDiameter / e.distanceToBound);
		}
		return demand;
	}

	/** Distance minimums describe the longest edge, including rectangular textures. */
	inline std::uint32_t DesiredDrop(std::uint32_t edge, std::uint32_t mips, double demand, std::uint32_t maximum,
		std::uint32_t minimumEdge = MinimumEdge)
	{
		if (!std::isfinite(demand) || demand <= 0 || !edge || !mips)
			return 0;
		std::uint32_t drop = 0;
		while (drop < std::min(maximum, MaximumDrop) && drop + 1 < mips &&
			   (edge >> (drop + 1)) >= std::max(minimumEdge, MinimumEdge) && (edge >> (drop + 1)) >= demand)
			++drop;
		return drop;
	}

	/** A cap applies to eligible textures even nearby; format alignment is applied separately. */
	inline std::uint32_t CappedDrop(std::uint32_t width, std::uint32_t height, std::uint32_t mips, std::uint32_t cap)
	{
		if (!cap)
			return 0;
		std::uint32_t drop = 0;
		while (drop < MaximumDrop && drop + 1 < mips && (std::max(width, height) >> drop) > cap)
			++drop;
		return drop;
	}

	enum class PressureChange
	{
		None,
		Entered,
		Recovered
	};

	struct Pressure
	{
		bool conserving = false;
		std::uint64_t healthySince = 0;
		std::uint64_t lastSampleMs = 0;
		/** Invalid or interrupted observations cannot authorize automatic refill. */
		PressureChange Update(std::uint64_t now, std::uint64_t sampledAt, bool valid, std::uint64_t budget, std::uint64_t usage,
			std::uint64_t reserve = Util::TextureMemoryPolicy::DefaultReserveMiB * MiB)
		{
			if (!valid || !budget || now < sampledAt || now - sampledAt > MaximumSampleAgeMs) {
				healthySince = 0;
				return PressureChange::None;
			}
			if (sampledAt < lastSampleMs || sampledAt - lastSampleMs > MaximumSampleAgeMs)
				healthySince = 0;
			lastSampleMs = sampledAt;
			const auto free = budget > usage ? budget - usage : 0;
			if (free <= reserve) {
				const bool entered = !conserving;
				conserving = true;
				healthySince = 0;
				return entered ? PressureChange::Entered : PressureChange::None;
			} else if (free >= reserve && free - reserve >= Util::TextureMemoryPolicy::RefillGapBytes) {
				if (!healthySince)
					healthySince = sampledAt;
				if (conserving && sampledAt >= healthySince && sampledAt - healthySince >= HealthyWindowMs) {
					conserving = false;
					return PressureChange::Recovered;
				}
			} else {
				healthySince = 0;
			}
			return PressureChange::None;
		}
	};
}
