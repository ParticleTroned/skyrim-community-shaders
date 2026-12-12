#pragma once

#include <atomic>
#include <cstdint>

namespace CSX::ProfilerRecording::WorldDetail
{
	inline constexpr unsigned kMaximumScopesPerFrame = 16;
	inline std::atomic_bool enabled{ false };
	inline std::atomic_bool effectsHookAvailable{ false };
	inline std::atomic_uint64_t skippedScopes{ 0 };
	inline std::atomic<const void*> ownerThread{ nullptr };
	inline std::atomic_uint64_t generation{ 0 };
	inline thread_local unsigned char threadTag;
	struct Budget
	{
		uint32_t frame = 0;
		unsigned used = 0;
		bool initialized = false;
	};
	inline thread_local Budget budget;

	/** Publish a new capture before allowing any render scopes. */
	inline void Start(bool requested) noexcept
	{
		skippedScopes.store(0, std::memory_order_relaxed);
		ownerThread.store(nullptr, std::memory_order_relaxed);
		generation.fetch_add(1, std::memory_order_relaxed);
		enabled.store(requested, std::memory_order_release);
	}

	/** Frame boundaries identify the profiler's owner thread for this session. */
	inline void BindOwner() noexcept
	{
		budget = {};
		ownerThread.store(&threadTag, std::memory_order_release);
	}

	/** Never touch profiler state or engine frame data from an unverified thread. */
	inline bool OnOwnerThread() noexcept
	{
		if (ownerThread.load(std::memory_order_acquire) == &threadTag)
			return true;
		skippedScopes.fetch_add(1, std::memory_order_relaxed);
		return false;
	}

	/** Disabled hooks return before accessing TLS, profiler state or counters. */
	inline bool IsActiveOnOwnerThread() noexcept
	{
		return enabled.load(std::memory_order_acquire) && OnOwnerThread();
	}

	/** Bound optional query pressure on each rendering thread. */
	inline bool Admit(uint32_t frame) noexcept
	{
		if (!budget.initialized || budget.frame != frame) {
			budget = { frame, 0, true };
		}
		if (budget.used >= kMaximumScopesPerFrame) {
			skippedScopes.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		++budget.used;
		return true;
	}
}
