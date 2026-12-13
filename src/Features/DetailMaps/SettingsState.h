#pragma once

#include "Features/DetailMapsConfig.h"

#include <atomic>
#include <mutex>
#include <utility>

namespace DetailMapsConfig
{
	/** @brief Publishes complete settings transactions to the render thread. */
	class SettingsState
	{
	public:
		Settings Get() const
		{
			std::lock_guard lock(mutex);
			return settings;
		}

		template <class Edit>
		Settings Update(Edit&& edit)
		{
			std::lock_guard lock(mutex);
			auto next = settings;
			std::forward<Edit>(edit)(next);
			Clamp(next);
			settings = next;
			enabled.store(next.Enabled, std::memory_order_release);
			dirty.store(true, std::memory_order_release);
			return next;
		}

		bool Enabled() const { return enabled.load(std::memory_order_acquire); }

		bool Consume(Settings& target)
		{
			if (!dirty.exchange(false, std::memory_order_acq_rel))
				return false;
			std::lock_guard lock(mutex);
			target = settings;
			return true;
		}

	private:
		mutable std::mutex mutex;
		Settings settings;
		std::atomic_bool enabled{ false }, dirty{ true };
	};
}
