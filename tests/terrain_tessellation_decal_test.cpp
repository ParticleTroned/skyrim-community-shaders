#include "Features/TerrainTessellation/TerrainTessellationDecalProtection.h"

#include <cstdio>
#include <memory>
#include <stdexcept>

namespace
{
	using Registry = TerrainTessellationDecals::ProtectionRegistry<std::shared_ptr<int>>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void AdvanceFrame(Registry& registry)
	{
		while (!registry.TakeRetired().empty()) {}
	}
}

int main()
{
	try {
		int firstDecal{}, secondDecal{}, thirdDecal{}, firstGeometry{}, secondGeometry{}, thirdGeometry{};
		Registry registry(2, 3);
		Require(!registry.Release(&firstDecal), "Untracked decal destruction must not schedule retirement");
		auto first = std::make_shared<int>(1);
		auto second = std::make_shared<int>(2);
		std::weak_ptr<int> firstLifetime = first;
		Require(registry.Capture(&firstDecal, &firstGeometry, first), "First collection must protect terrain immediately");
		Require(registry.Contains(&firstGeometry), "Collected geometry must be protected before frame publication");
		Require(registry.Capture(&firstDecal, &firstGeometry, first), "Repeated collector calls must be idempotent");
		Require(registry.AssociationCount() == 1 && registry.DecalCount() == 1 && registry.QuadCount() == 1,
			"Duplicate calls must not create additional lifetime references");
		Require(registry.Capture(&secondDecal, &firstGeometry, first), "Multiple decals may share terrain");
		Require(registry.Capture(&secondDecal, &secondGeometry, second), "One decal may span adjacent quads");
		Require(!registry.Capture(&thirdDecal, &thirdGeometry, second), "Capacity exhaustion must reject further tracking");
		Require(registry.AssociationCount() == 3 && registry.QuadCount() == 2, "Capacity rejection must leave state unchanged");
		first.reset();
		Require(registry.Release(&firstDecal), "Tracked decal destruction must schedule retirement");
		Require(!registry.Release(&firstDecal), "Repeated decal destruction must not schedule retirement again");
		AdvanceFrame(registry);
		Require(!firstLifetime.expired() && registry.Contains(&firstGeometry), "A remaining decal must retain shared geometry");
		registry.Release(&secondDecal);
		Require(registry.Contains(&firstGeometry) && registry.Contains(&secondGeometry), "Destruction must retain this frame's native surface");
		Require(!firstLifetime.expired(), "Geometry must remain owned until frame retirement");
		AdvanceFrame(registry);
		Require(firstLifetime.expired() && registry.QuadCount() == 0 && registry.DecalCount() == 0 && registry.AssociationCount() == 0,
			"Frame retirement must release expired geometry and every lifetime association");

		Require(registry.Capture(&firstDecal, &firstGeometry, second), "Reused decal addresses must start a fresh lifetime");
		registry.Release(&firstDecal);
		Require(registry.Capture(&firstDecal, &firstGeometry, second), "Recollection before retirement must cancel native release");
		AdvanceFrame(registry);
		Require(registry.Contains(&firstGeometry), "Revived geometry must survive frame retirement");
		registry.Release(&firstDecal);
		AdvanceFrame(registry);
		Require(registry.QuadCount() == 0, "Revived geometry must retire after its final decal dies");

		Registry bounded(1, 1);
		Require(bounded.Capture(&firstDecal, &firstGeometry, second), "Bounded registry must admit its first geometry");
		bounded.Release(&firstDecal);
		Require(!bounded.Capture(&secondDecal, &secondGeometry, second), "Unretired geometry must count toward the ownership bound");
		AdvanceFrame(bounded);
		Require(bounded.Capture(&secondDecal, &secondGeometry, second), "Retired ownership capacity must become reusable");
		Require(!bounded.Capture(nullptr, &secondGeometry, second), "Null decal identities must be rejected");
		Require(!bounded.Capture(&secondDecal, nullptr, second), "Null geometry identities must be rejected");
		std::puts("Terrain tessellation decal lifetime protection passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
