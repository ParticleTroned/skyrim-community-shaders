#pragma once

#include <algorithm>
#include <cstddef>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TerrainTessellationDecals
{
	/** Tracks native geometry ownership without retaining decals or extending their lifetime. */
	template <class GeometryOwner>
	class ProtectionRegistry
	{
		static_assert(std::is_nothrow_move_constructible_v<GeometryOwner>);
		struct Quad
		{
			GeometryOwner owner;
			size_t decals = 0;
			bool retirementQueued = false;
		};
		using Quads = std::unordered_map<const void*, Quad>;

	public:
		explicit ProtectionRegistry(size_t maximumDecals = 4096, size_t maximumAssociations = 16384) :
			maximumDecals(maximumDecals), maximumAssociations(maximumAssociations)
		{
			pendingRetirement.reserve(maximumAssociations);
		}

		/** Registers an association once; false means tracking cannot safely admit more geometry. */
		bool Capture(const void* decal, const void* geometry, GeometryOwner owner)
		{
			if (!decal || !geometry)
				return false;
			auto found = decals.find(decal);
			if (found != decals.end() && std::ranges::find(found->second, geometry) != found->second.end())
				return true;
			if (associations == maximumAssociations || (found == decals.end() && decals.size() == maximumDecals))
				return false;
			if (!quads.contains(geometry) && quads.size() == maximumAssociations)
				return false;
			auto [entry, inserted] = decals.try_emplace(decal);
			try {
				// Finish allocations before publishing the association and its reference count.
				entry->second.reserve(entry->second.size() + 1);
				auto [quad, newQuad] = quads.try_emplace(geometry, Quad{ std::move(owner), 0 });
				(void)newQuad;
				entry->second.push_back(geometry);
				++quad->second.decals;
				++associations;
			} catch (...) {
				if (inserted)
					decals.erase(entry);
				throw;
			}
			return true;
		}

		/** Removes decal identity immediately, leaving its geometry protected through this frame. */
		bool Release(const void* decal)
		{
			const auto found = decals.find(decal);
			if (found == decals.end())
				return false;
			for (const auto* geometry : found->second) {
				auto& quad = quads.find(geometry)->second;
				if (--quad.decals == 0 && !quad.retirementQueued) {
					pendingRetirement.push_back(geometry);
					quad.retirementQueued = true;
				}
			}
			associations -= found->second.size();
			decals.erase(found);
			return true;
		}

		/** Extracts one unused geometry so its owner can be released outside the registry lock. */
		typename Quads::node_type TakeRetired()
		{
			while (!pendingRetirement.empty()) {
				const auto found = quads.find(pendingRetirement.back());
				pendingRetirement.pop_back();
				if (found->second.decals == 0)
					return quads.extract(found);
				found->second.retirementQueued = false;
			}
			return {};
		}

		bool Contains(const void* geometry) const { return quads.contains(geometry); }
		size_t DecalCount() const { return decals.size(); }
		size_t QuadCount() const { return quads.size(); }
		size_t AssociationCount() const { return associations; }

	private:
		const size_t maximumDecals;
		const size_t maximumAssociations;
		size_t associations = 0;
		std::unordered_map<const void*, std::vector<const void*>> decals;
		Quads quads;
		std::vector<const void*> pendingRetirement;
	};
}
