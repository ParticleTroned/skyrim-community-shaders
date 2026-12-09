#pragma once

#include "GeometryDemand.h"
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace StreamingTextures
{
	struct MaterialDemand
	{
		MaterialTextureSlots slots{};
		std::optional<ReferenceBounds> bounds;
		double edge = 0;
		std::uint32_t categories = 0;
		bool valid = false;
	};
	/** Cache only within one renderer-owned update; collisions recompute without retaining scene resources. */
	class MaterialDemandCache
	{
	public:
		MaterialDemandCache() : entries(Capacity) {}
#ifdef DEVBENCH_BRIDGE_ENABLED
		struct Snapshot
		{
			std::uint64_t hits = 0, computations = 0;
		};
		[[nodiscard]] Snapshot GetSnapshot() const noexcept { return statistics; }
#endif
		class Update
		{
		public:
			explicit Update(MaterialDemandCache& value) : cache(value) { cache.Begin(); }
			~Update() { cache.End(); }
			Update(const Update&) = delete;
			Update& operator=(const Update&) = delete;

		private:
			MaterialDemandCache& cache;
		};
		void Begin() noexcept
		{
			Invalidate();
			active = true;
			boundsBudget = {};
		}
		void End() noexcept { active = false; }
		void Invalidate() noexcept
		{
			if (++generation == 0) {
				for (auto& entry : entries)
					entry.generation = 0;
				++generation;
			}
		}
		Util::GeometryBoundsBudget boundsBudget;
		template <class Compute>
		const MaterialDemand& Get(const RE::BSGeometry* geometry, bool actor, Compute&& compute, bool worldObject = false)
		{
			if (!active) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				++statistics.computations;
#endif
				uncached = std::forward<Compute>(compute)();
				return uncached;
			}
			const auto address = reinterpret_cast<std::uintptr_t>(geometry);
			auto& entry = entries[((address >> 4) ^ (address >> 13)) % Capacity];
			if (entry.generation != generation || entry.geometry != geometry || entry.actor != actor || entry.worldObject != worldObject) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				++statistics.computations;
#endif
				entry.value = std::forward<Compute>(compute)();
				entry.geometry = geometry;
				entry.actor = actor;
				entry.worldObject = worldObject;
				entry.generation = generation;
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			else {
				++statistics.hits;
			}
#endif
			return entry.value;
		}

	private:
		static constexpr std::size_t Capacity = 256;
		struct Entry
		{
			MaterialDemand value;
			const RE::BSGeometry* geometry = nullptr;
			std::uint64_t generation = 0;
			bool actor = false, worldObject = false;
		};
		std::vector<Entry> entries;
		MaterialDemand uncached;
		std::uint64_t generation = 0;
		bool active = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		Snapshot statistics;
#endif
	};
}
