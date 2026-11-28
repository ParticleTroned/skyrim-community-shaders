#pragma once

#include <EASTL/vector.h>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <shared_mutex>

namespace LightLimitFixDetail
{
	/** One render-thread producer prepares values while AI readers retain the complete publication. */
	template <class Light>
	class ParticleLightDetection
	{
	public:
		void Reserve(std::size_t capacity)
		{
			pending.reserve(capacity);
			published.reserve(capacity);
		}

		/** Sample the render-owned preference once; AI readers never access mutable settings. */
		void Begin(bool enabled)
		{
			collecting = enabled;
			pending.clear();
			if (!enabled)
				Clear();
		}

		[[nodiscard]] bool Collecting() const { return collecting; }
		void Add(const Light& light) { pending.push_back(light); }

		/** Publish only completed values; preparation and old-buffer reuse need no reader lock. */
		void Publish()
		{
			if (!collecting)
				return;
			if (pending.empty()) {
				Clear();
				return;
			}
			std::unique_lock lock(mutex);
			published.swap(pending);
			available.store(true, std::memory_order_release);
		}

		/** Invalidate on disable or missing render dependencies without locking an idle publication. */
		void Clear()
		{
			if (!available.load(std::memory_order_acquire))
				return;
			available.store(false, std::memory_order_release);
			std::unique_lock lock(mutex);
			published.clear();
		}

		/** Disabled and empty publications return before acquiring the shared lock. */
		template <class Visitor>
		void Read(Visitor&& visit) const
		{
			if (!available.load(std::memory_order_acquire))
				return;
			std::shared_lock lock(mutex);
			for (const auto& light : published)
				visit(light);
		}

	private:
		mutable std::shared_mutex mutex;
		std::atomic<bool> available{ false };
		bool collecting = false;
		eastl::vector<Light> pending, published;
	};
}
