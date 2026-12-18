#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace TerrainTessellationDecals
{
	/** Stack-owned provenance; linking and access require the decal registry lock. */
	class SourceObservation
	{
	public:
		explicit SourceObservation(const void* source) noexcept : source(source) {}
		SourceObservation(const SourceObservation&) = delete;
		SourceObservation& operator=(const SourceObservation&) = delete;
		void Link(SourceObservation*& first) noexcept
		{
			next = first;
			first = this;
		}
		void Unlink(SourceObservation*& first) noexcept
		{
			for (auto** entry = &first; *entry; entry = &(*entry)->next)
				if (*entry == this) {
					*entry = next;
					return;
				}
		}
		static SourceObservation* Find(SourceObservation* first, const void* source) noexcept
		{
			for (auto* entry = first; entry; entry = entry->next)
				if (entry->source == source)
					return entry;
			return nullptr;
		}
		bool terrainOnly = true;
		bool terrainSeen = false;

	private:
		const void* source;
		SourceObservation* next = nullptr;
	};

	/** Tracks native geometry ownership without retaining decals or extending their lifetime. */
	template <class GeometryOwner, class DecalData = std::monostate>
	class ProtectionRegistry
	{
		static_assert(std::is_nothrow_move_constructible_v<GeometryOwner>);
		struct Quad
		{
			GeometryOwner owner;
			std::vector<const void*> decals;
			bool retirementQueued = false;
		};
		using Quads = std::unordered_map<const void*, Quad>;
		struct Decal
		{
			std::vector<const void*> geometries;
			DecalData data;
			uint64_t generation = 0;
			bool terrainOnly = false;
		};

	public:
		explicit ProtectionRegistry(size_t maximumDecals = 4096, size_t maximumAssociations = 16384) :
			maximumDecals(maximumDecals), maximumAssociations(maximumAssociations)
		{
			pendingRetirement.reserve(maximumAssociations);
		}

		/** Registers an association once; false means tracking cannot safely admit more geometry. */
		bool Capture(const void* decal, const void* geometry, GeometryOwner owner, bool terrainOnly = true)
		{
			if (!decal || !geometry)
				return false;
			auto found = decals.find(decal);
			if (found != decals.end() && std::ranges::find(found->second.geometries, geometry) != found->second.geometries.end())
				return true;
			if (associations == maximumAssociations || (found == decals.end() &&
														   (decals.size() == maximumDecals || nextGeneration == std::numeric_limits<uint64_t>::max())))
				return false;
			if (!quads.contains(geometry) && quads.size() == maximumAssociations)
				return false;
			auto [entry, inserted] = decals.try_emplace(decal);
			if (inserted) {
				entry->second.terrainOnly = terrainOnly;
				entry->second.generation = ++nextGeneration;
			}
			try {
				// Finish allocations before publishing the association and its reference count.
				entry->second.geometries.reserve(entry->second.geometries.size() + 1);
				auto [quad, newQuad] = quads.try_emplace(geometry, Quad{ std::move(owner), {} });
				try {
					quad->second.decals.reserve(quad->second.decals.size() + 1);
				} catch (...) {
					if (newQuad)
						quads.erase(quad);
					throw;
				}
				entry->second.geometries.push_back(geometry);
				quad->second.decals.push_back(decal);
				++associations;
			} catch (...) {
				if (inserted)
					decals.erase(entry);
				throw;
			}
			return true;
		}

		/** Disqualifies an observed decal when any contributing geometry is not terrain. */
		void ObserveOtherSource(const void* decal)
		{
			if (const auto found = decals.find(decal); found != decals.end())
				found->second.terrainOnly = false;
		}

		/** Removes decal identity immediately, leaving its geometry protected through this frame. */
		bool Release(const void* decal)
		{
			const auto found = decals.find(decal);
			if (found == decals.end())
				return false;
			for (const auto* geometry : found->second.geometries) {
				auto& quad = quads.find(geometry)->second;
				std::erase(quad.decals, decal);
				if (quad.decals.empty() && !quad.retirementQueued) {
					pendingRetirement.push_back(geometry);
					quad.retirementQueued = true;
				}
			}
			associations -= found->second.geometries.size();
			decals.erase(found);
			return true;
		}

		/** Extracts one unused geometry so its owner can be released outside the registry lock. */
		typename Quads::node_type TakeRetired()
		{
			while (!pendingRetirement.empty()) {
				const auto found = quads.find(pendingRetirement.back());
				pendingRetirement.pop_back();
				if (found->second.decals.empty())
					return quads.extract(found);
				found->second.retirementQueued = false;
			}
			return {};
		}

		/** Access requires the same external lock that protects collection and destruction. */
		DecalData* Data(const void* decal)
		{
			const auto found = decals.find(decal);
			return found == decals.end() || found->second.geometries.empty() ? nullptr : &found->second.data;
		}

		/** Identifies an observed lifetime even when its first surface has not been published. */
		uint64_t Generation(const void* decal) const
		{
			const auto found = decals.find(decal);
			return found == decals.end() ? 0 : found->second.generation;
		}
		/** Rejects stale snapshots across native address reuse and concurrent surface updates. */
		bool PublishData(const void* decal, uint64_t generation, const DecalData& expected, DecalData value)
		{
			auto* data = Data(decal);
			if (!data || generation == 0 || Generation(decal) != generation || *data != expected)
				return false;
			*data = std::move(value);
			return true;
		}

		/** Visits only decals attached to this geometry, without scanning unrelated decals. */
		template <class Visitor>
		void Visit(const void* geometry, Visitor&& visitor) const
		{
			const auto found = quads.find(geometry);
			if (found == quads.end())
				return;
			for (const auto* id : found->second.decals) {
				const auto& decal = decals.at(id);
				visitor(decal.data, decal.geometries.size() + size_t(!decal.terrainOnly));
			}
		}

		bool Contains(const void* geometry) const { return quads.contains(geometry); }
		/** Single-source decals can share one validated terrain patch field. */
		template <class Visitor>
		void VisitSingleSource(Visitor&& visitor) const
		{
			for (const auto& [id, decal] : decals)
				if (decal.terrainOnly && decal.geometries.size() == 1)
					visitor(decal.data, quads.at(decal.geometries.front()).owner);
		}
		size_t DecalCount() const { return decals.size(); }
		size_t QuadCount() const { return quads.size(); }
		size_t AssociationCount() const { return associations; }

	private:
		const size_t maximumDecals;
		const size_t maximumAssociations;
		size_t associations = 0;
		uint64_t nextGeneration = 0;
		std::unordered_map<const void*, Decal> decals;
		Quads quads;
		std::vector<const void*> pendingRetirement;
	};
}
