#pragma once

#include "RestorationPriority.h"
#include <cstddef>
#include <optional>
#include <unordered_map>

namespace StreamingTextures
{
	/** Retain bounded restore priorities across discovery batches; dispatch still requires live validation. */
	template <std::size_t Capacity>
	class RestorationQueue
	{
	public:
		void Begin(std::uint64_t value)
		{
			if (epoch != value) {
				epoch = value;
				pending.clear();
			}
			if (++pass == 0)
				pending.clear();
		}
		void Forget(std::uint64_t serial) { pending.erase(serial); }
		[[nodiscard]] std::size_t Size() const noexcept { return pending.size(); }
		[[nodiscard]] bool Observed(std::uint64_t serial) const
		{
			const auto entry = pending.find(serial);
			return entry != pending.end() && entry->second.pass == pass;
		}
		void Observe(const RestorationPriority& priority, std::uint64_t now)
		{
			if (!priority.kind) {
				Forget(priority.serial);
				return;
			}
			if (auto entry = pending.find(priority.serial); entry != pending.end()) {
				entry->second = { priority, pass };
				return;
			}
			if (pending.size() >= Capacity) {
				auto worst = pending.begin();
				for (auto entry = pending.begin(); entry != pending.end(); ++entry)
					if (worst->second.priority.BetterThan(entry->second.priority, now))
						worst = entry;
				if (worst == pending.end() || !priority.BetterThan(worst->second.priority, now))
					return;
				pending.erase(worst);
			}
			pending.emplace(priority.serial, Entry{ priority, pass });
		}
		[[nodiscard]] std::optional<RestorationPriority> Best(std::uint64_t now) const
		{
			std::optional<RestorationPriority> result;
			for (const auto& [serial, entry] : pending)
				if (!result || entry.priority.BetterThan(*result, now))
					result = entry.priority;
			return result;
		}

	private:
		struct Entry
		{
			RestorationPriority priority;
			std::uint64_t pass;
		};
		std::uint64_t epoch = 0, pass = 0;
		std::unordered_map<std::uint64_t, Entry> pending;
	};
}
