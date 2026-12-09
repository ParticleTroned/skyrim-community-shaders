#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace StreamingTextures
{
	/** Publish complete scene scans lazily without discarding the previous consumers mid-scan. */
	template <class Consumer>
	struct ConsumerInventory
	{
		std::vector<Consumer> committed, scanning;
		std::uint64_t seen = 0, verified = 0;
		bool unverifiedConsumer = false;

		void Promote(std::uint64_t completeScan)
		{
			if (completeScan && seen == completeScan && verified != completeScan) {
				committed.swap(scanning);
				scanning.clear();
				verified = completeScan;
				unverifiedConsumer = false;
			}
		}
		void Observe(std::uint64_t scan, std::uint64_t completeScan)
		{
			if (seen != scan) {
				Promote(completeScan);
				scanning.clear();
				seen = scan;
			}
		}
		/** New consumer identities revoke the old snapshot until the whole scan completes. */
		template <class Equal>
		void Add(Consumer consumer, Equal equal)
		{
			// Stable traversal order avoids searching the shared-consumer list on ordinary rescans.
			const auto index = scanning.size();
			if (!unverifiedConsumer && (!verified ||
										   ((index >= committed.size() || !equal(committed[index], consumer)) &&
											   std::none_of(committed.begin(), committed.end(), [&](const auto& previous) { return equal(previous, consumer); }))))
				unverifiedConsumer = true;
			scanning.push_back(std::move(consumer));
		}
		[[nodiscard]] bool Ready(std::uint64_t completeScan) const noexcept
		{
			return completeScan && verified == completeScan && !committed.empty() && !unverifiedConsumer;
		}
		void Clear()
		{
			committed.clear();
			scanning.clear();
			seen = verified = 0;
			unverifiedConsumer = false;
		}
		[[nodiscard]] bool Expired(std::uint64_t completeScan) const noexcept { return !seen || seen < completeScan; }
	};
}
