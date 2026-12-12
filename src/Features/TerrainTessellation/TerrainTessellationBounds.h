#pragma once

#include <memory>
#include <unordered_map>
#include <vector>

namespace RE
{
	class BSGeometry;
	class BSMultiBoundShape;
	class NiAVObject;
	class NiPoint3;
}

/** Owns conservative explicit ancestor bounds; all operations run at the scene frame boundary. */
class TerrainTessellationBounds
{
	struct LeaseState;

public:
	using Lease = std::shared_ptr<LeaseState>;

	/** Expands verified world-space AABB ancestors; unsupported shapes leave the quad native. */
	bool Acquire(RE::BSGeometry& geometry, const RE::NiPoint3& worldMinimum, const RE::NiPoint3& worldMaximum,
		std::vector<Lease>& leases);
	/** Checks that the current ancestor chain still owns the published culling shapes. */
	static bool Validate(RE::BSGeometry& geometry, const std::vector<Lease>& leases);
	/** Refreshes native world bounds with a bounded ancestor walk. */
	static void RefreshWorldBounds(RE::NiAVObject& object);
	/** Removes expired ownership records after the last quad restores an ancestor bound. */
	void Prune();

private:
	std::unordered_map<RE::BSMultiBoundShape*, std::weak_ptr<LeaseState>> records;
};
