#pragma once

#include <EASTL/hash_map.h>
#include <EASTL/vector.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace LightLimitFixDetail
{
	/** Caller-locked cache with bounded maintenance independent of hash-table iterator lifetime. */
	template <class Key, class Value, class Hash>
	class ParticleLightCache
	{
	public:
		/** Initialize before collection; reserve the key schedule to avoid maintenance allocations. */
		void Reserve(std::size_t initialEntries, std::size_t maximumEntries)
		{
			entries.reserve(initialEntries);
			keys.reserve(maximumEntries);
			limit = maximumEntries;
		}

		[[nodiscard]] std::size_t Size() const { return entries.size(); }

		/** The returned value is valid only while the caller holds the cache lock. */
		Value* Find(const Key& key)
		{
			const auto it = entries.find(key);
			return it == entries.end() ? nullptr : &it->second.value;
		}

		/** Replace values without changing the maintenance slot; reject new keys at capacity. */
		void Store(const Key& key, Value value)
		{
			if (auto it = entries.find(key); it != entries.end()) {
				it->second.value = std::move(value);
			} else if (keys.size() < limit) {
				keys.push_back(key);
				try {
					entries.emplace(key, Entry{ std::move(value), keys.size() - 1 });
				} catch (...) {
					keys.pop_back();
					throw;
				}
			}
		}

		/** Amortize one pass over 120 updates, with at most 512 checks in any frame. */
		template <class Expired>
		void Prune(std::uint32_t frame, Expired&& expired)
		{
			if (lastFrame == frame)
				return;
			lastFrame = frame;
			if (keys.empty())
				return;
			// Keep the window's budget as entries expire so the last few do not linger.
			population = windowFrame ? std::max(population, keys.size()) : keys.size();
			windowFrame = (windowFrame + 1) % SweepFrames;
			credit += population;
			const auto checks = std::min({ credit / SweepFrames, MaximumChecksPerFrame, keys.size() });
			credit %= SweepFrames;
			for (std::size_t checked = 0; checked < checks && !keys.empty(); ++checked) {
				if (cursor >= keys.size())
					cursor = 0;
				const auto it = entries.find(keys[cursor]);
				if (expired(it->second.value))
					EraseEntry(it);
				else
					++cursor;
			}
		}

	private:
		struct Entry
		{
			Value value;
			std::size_t slot;
		};
		using Entries = eastl::hash_map<Key, Entry, Hash>;
		Entries entries;
		eastl::vector<Key> keys;
		std::size_t limit = 0, cursor = 0, credit = 0, population = 0, windowFrame = 0;
		std::optional<std::uint32_t> lastFrame;
		static constexpr std::size_t SweepFrames = 120;
		static constexpr std::size_t MaximumChecksPerFrame = 512;

		void EraseEntry(typename Entries::iterator it)
		{
			const auto slot = it->second.slot;
			if (slot + 1 != keys.size()) {
				keys[slot] = keys.back();
				entries.find(keys[slot])->second.slot = slot;
			}
			keys.pop_back();
			entries.erase(it);
			if (keys.empty())
				cursor = credit = population = windowFrame = 0;
		}
	};
}
