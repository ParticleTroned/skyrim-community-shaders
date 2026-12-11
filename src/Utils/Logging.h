#pragma once

#include <atomic>

namespace Util
{
	/** Atomically admits one diagnostic until its owner rearms the flag. */
	class OnceFlag
	{
	public:
		[[nodiscard]] bool First() noexcept
		{
			return !fired.load(std::memory_order_relaxed) &&
			       !fired.exchange(true, std::memory_order_relaxed);
		}

		/** Rearms diagnostics only; this does not synchronize resource recovery. */
		void Reset() noexcept
		{
			if (fired.load(std::memory_order_relaxed))
				fired.store(false, std::memory_order_relaxed);
		}

	private:
		std::atomic<bool> fired{ false };
	};
}
