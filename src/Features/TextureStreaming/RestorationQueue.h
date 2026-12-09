#pragma once

#include "RestorationPriority.h"
#include <array>
#include <cstddef>
#include <optional>
#include <unordered_map>

namespace StreamingTextures
{
	/** Bounded indexed heaps retain both priority extremes; dispatch still requires live validation. */
	template <std::size_t Capacity>
	class RestorationQueue
	{
		static_assert(Capacity > 0);
		struct Entry
		{
			RestorationPriority priority;
			std::uint64_t pass = 0;
			std::size_t best = 0, worst = 0;
		};
		using Heap = std::array<std::size_t, Capacity>;

	public:
		RestorationQueue()
		{
			lookup.reserve(Capacity);
			Clear();
		}
		void Begin(std::uint64_t value)
		{
			if (epoch != value) {
				epoch = value;
				Clear();
			}
			if (++pass == 0)
				Clear();
		}
		void Forget(std::uint64_t serial)
		{
			const auto found = lookup.find(serial);
			if (found == lookup.end())
				return;
			const auto slot = found->second;
			lookup.erase(found);
			Remove(best, entries[slot].best, true);
			Remove(worst, entries[slot].worst, false);
			free[freeCount++] = slot;
		}
		[[nodiscard]] std::size_t Size() const noexcept { return lookup.size(); }
		[[nodiscard]] bool Observed(std::uint64_t serial) const
		{
			const auto found = lookup.find(serial);
			return found != lookup.end() && entries[found->second].pass == pass;
		}
		void Observe(const RestorationPriority& priority, std::uint64_t now)
		{
			if (!priority.kind) {
				Forget(priority.serial);
				return;
			}
			Refresh(now);
			if (const auto found = lookup.find(priority.serial); found != lookup.end()) {
				auto& entry = entries[found->second];
				entry.pass = pass;
				if (entry.priority == priority)
					return;
				entry.priority = priority;
				Repair(best, entry.best, true);
				Repair(worst, entry.worst, false);
			} else {
				if (!freeCount) {
					const auto& last = entries[worst[0]].priority;
					if (!priority.BetterThan(last, now))
						return;
					Forget(last.serial);
				}
				const auto slot = free[freeCount - 1], position = Size();
				lookup.emplace(priority.serial, slot);
				--freeCount;
				entries[slot] = { priority, pass, position, position };
				best[position] = worst[position] = slot;
				Repair(best, position, true);
				Repair(worst, position, false);
			}
			ScheduleAging(priority, now);
		}
		[[nodiscard]] std::optional<RestorationPriority> Best(std::uint64_t now)
		{
			Refresh(now);
			return Size() ? std::optional(entries[best[0]].priority) : std::nullopt;
		}

	private:
		std::array<Entry, Capacity> entries{};
		Heap best{}, worst{}, free{};
		std::unordered_map<std::uint64_t, std::size_t> lookup;
		std::size_t freeCount = Capacity;
		std::uint64_t epoch = 0, pass = 0, rankedAt = 0, nextAging = UINT64_MAX;
		void Clear()
		{
			lookup.clear();
			freeCount = Capacity;
			for (std::size_t i = 0; i < Capacity; ++i)
				free[i] = i;
			rankedAt = 0;
			nextAging = UINT64_MAX;
		}
		bool Before(std::size_t a, std::size_t b, bool highest) const
		{
			return highest ? entries[a].priority.BetterThan(entries[b].priority, rankedAt) : entries[b].priority.BetterThan(entries[a].priority, rankedAt);
		}
		void Position(const Heap& heap, std::size_t index, bool highest)
		{
			(highest ? entries[heap[index]].best : entries[heap[index]].worst) = index;
		}
		void Swap(Heap& heap, std::size_t a, std::size_t b, bool highest)
		{
			std::swap(heap[a], heap[b]);
			Position(heap, a, highest);
			Position(heap, b, highest);
		}
		void Down(Heap& heap, std::size_t index, bool highest)
		{
			for (auto child = index * 2 + 1; child < Size(); child = index * 2 + 1) {
				if (child + 1 < Size() && Before(heap[child + 1], heap[child], highest))
					++child;
				if (!Before(heap[child], heap[index], highest))
					break;
				Swap(heap, index, child, highest);
				index = child;
			}
		}
		void Repair(Heap& heap, std::size_t index, bool highest)
		{
			if (index && Before(heap[index], heap[(index - 1) / 2], highest)) {
				do {
					const auto parent = (index - 1) / 2;
					Swap(heap, index, parent, highest);
					index = parent;
				} while (index && Before(heap[index], heap[(index - 1) / 2], highest));
			} else {
				Down(heap, index, highest);
			}
		}
		void Remove(Heap& heap, std::size_t index, bool highest)
		{
			if (index < Size()) {
				heap[index] = heap[Size()];
				Position(heap, index, highest);
				Repair(heap, index, highest);
			}
		}
		void ScheduleAging(const RestorationPriority& priority, std::uint64_t now)
		{
			if (priority.waitingSince && priority.waitingSince <= UINT64_MAX - RestorationPriority::maximumWaitMilliseconds) {
				const auto due = priority.waitingSince + RestorationPriority::maximumWaitMilliseconds;
				if (due > now)
					nextAging = std::min(nextAging, due);
			}
		}
		void Refresh(std::uint64_t now)
		{
			const bool rebuild = now < rankedAt || now >= nextAging;
			rankedAt = now;
			if (!rebuild)
				return;
			nextAging = UINT64_MAX;
			for (const auto& [serial, slot] : lookup)
				ScheduleAging(entries[slot].priority, now);
			for (auto i = Size() / 2; i > 0; --i) {
				Down(best, i - 1, true);
				Down(worst, i - 1, false);
			}
		}
	};
}
