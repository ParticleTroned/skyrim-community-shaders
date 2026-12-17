#include "Features/TerrainTessellation/TerrainTessellationDecalProtection.h"
#include "Features/TerrainTessellation/TerrainTessellationDecalSurface.h"
#include <limits>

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
	void TestSurfaces()
	{
		using namespace TerrainTessellationDecals;
		for (float value : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
			Require(!Footprint::FromSphere(value, 0, 1).valid && !Footprint::FromSphere(0, value, 1).valid &&
						!Footprint::FromSphere(0, 0, value).valid,
				"Nonfinite decal bounds must not reach shaders");
		Require(!Footprint::FromSphere(0, 0, 0).valid && !Footprint::FromSphere(0, 0, 8193).valid,
			"Unknown or oversized decal bounds must keep whole-chunk protection");
		const auto footprint = Footprint::FromSphere(30, -40, 10);
		Require(footprint.valid && footprint.bounds == Vector{ 20, -50, 40, -30 }, "Captured bounds must remain unpadded");
		Require(footprint.Aligned(0, 0).bounds == Vector{ 0, -128, 128, 0 },
			"Protection must retain every native patch touched by the decal");
		Require(Footprint::FromSphere(64, 64, 64).Aligned(0, 0).bounds == Vector{ -128, -128, 256, 256 },
			"Exact grid contacts must retain triangles on both sides");
		for (float origin : { -8192.0f, 0.0f, 4096.0f })
			for (int x = -257; x <= 257; ++x) {
				const auto source = Footprint::FromSphere(origin + float(x), origin - 21, 17);
				const auto aligned = source.Aligned(origin, origin);
				for (size_t axis = 0; axis < 2; ++axis) {
					Require(aligned.bounds[axis] < source.bounds[axis] && aligned.bounds[axis + 2] > source.bounds[axis + 2],
						"Grid protection must enclose every contact");
					Require(source.bounds[axis] - aligned.bounds[axis] <= 128 && aligned.bounds[axis + 2] - source.bounds[axis + 2] <= 128,
						"Grid alignment must not exceed one native interval per axis");
				}
			}
		Footprints masks;
		for (uint32_t count = 0; count < MaximumFootprints; ++count) masks.Add(footprint);
		Require(masks.count == MaximumFootprints && !masks.protectChunk, "The bounded footprint capacity must remain usable");
		masks.Add(footprint);
		Require(masks.protectChunk && masks.count == MaximumFootprints, "Overflow must fail closed without overrunning shader storage");
		masks = {};
		masks.Add({});
		Require(masks.protectChunk, "Unknown bounds must not silently lose protection");
		TerrainTessellationSurface::Heights heights{};
		for (uint32_t row = 0; row < 33; ++row)
			for (uint32_t column = 0; column < 33; ++column)
				heights[row * 33 + column] = float(column * 2 + row * 3);
		for (uint32_t row = 0; row < 32; ++row)
			for (uint32_t column = 0; column < 32; ++column)
				for (uint32_t face = 0; face < 2; ++face) {
					Patch patch;
					const auto point = [&](uint32_t dx, uint32_t dy) -> Vector {
						return { float(column + dx) * 128 - 2048, float(row + dy) * 128 - 2048,
							heights[(row + dy) * 33 + column + dx] + 0.25f, 1 };
					};
					const std::array corners = ((column ^ row) & 1) == 0 ?
					                               std::array{ point(1, 0), point(1, 1), point(0, 0), point(0, 1) } :
					                               std::array{ point(0, 0), point(1, 0), point(0, 1), point(1, 1) };
					patch.triangle = face == 0 ? std::array{ corners[0], corners[1], corners[2] } :
					                             std::array{ corners[3], corners[2], corners[1] };
					const auto quad = column / 16 + 2 * (row / 16);
					Require(BuildPatch(patch, heights, quad), "Native triangles on every checkerboard tile must be projectable");
					for (size_t corner = 0; corner < 4; ++corner)
						Require(patch.corners[corner][0] == corners[corner][0] && patch.corners[corner][1] == corners[corner][1] &&
									patch.corners[corner][2] == corners[corner][2] - 0.25f,
							"Projected decals must reuse the exact ground patch orientation and heights");
					auto invalid = patch;
					invalid.triangle[1] = invalid.triangle[0];
					Require(!BuildPatch(invalid, heights, quad), "Degenerate triangles must remain native");
					invalid = patch;
					invalid.triangle[0][2] += 64;
					Require(!BuildPatch(invalid, heights, quad), "Detached decal geometry must use footprint protection");
					Require(!BuildPatch(patch, heights, quad ^ 1), "A decal must not project onto a different terrain chunk");
				}
		TerrainTessellationSurface::Heights flat{};
		Patch narrow;
		narrow.triangle = { Vector{ 0, 0, 1, 1 }, Vector{ 93.00299835205078f, 73.00900268554688f, 1, 1 },
			Vector{ 84.63272857666016f, 66.43819427490234f, 1, 1 } };
		Require(!BuildPatch(narrow, flat, 3), "CPU-valid areas that cancel in float shader arithmetic must stay native");
		Patch reversed;
		reversed.triangle = { Vector{ 0, 0, 1, 1 }, Vector{ 128, 128, 1, 1 }, Vector{ 128, 0, 1, 1 } };
		Require(!BuildPatch(reversed, flat, 3), "Following must preserve native front-face winding");
		Patch crosses;
		crosses.triangle = { Vector{ -2048, -2048, 0, 1 }, Vector{ -1920, -2048, 2, 1 }, Vector{ -2048, -1920, 3, 1 } };
		Require(!BuildPatch(crosses, heights, 0), "A triangle spanning both native faces must be rejected");
		crosses.triangle[2][0] = -1800;
		Require(!BuildPatch(crosses, heights, 0), "A triangle spanning tiles must be rejected");
	}

	void TestSnapshotPublication()
	{
		TerrainTessellationDecals::ProtectionRegistry<std::shared_ptr<int>, std::shared_ptr<int>> registry;
		int decal{}, geometry{};
		auto owner = std::make_shared<int>(7);
		auto surface = std::make_shared<int>(1);
		Require(registry.Capture(&decal, &geometry, owner), "Initial lifetime capture failed");
		const auto firstGeneration = registry.Generation(&decal);
		registry.Release(&decal);
		Require(registry.BeginSourceObservation(&decal) && registry.Capture(&decal, &geometry, owner), "Reused lifetime capture failed");
		const auto secondGeneration = registry.Generation(&decal);
		Require(firstGeneration != 0 && secondGeneration != firstGeneration,
			"Decal address reuse must create a distinct lifetime even before a surface exists");
		Require(!registry.PublishData(&decal, firstGeneration, {}, surface) && !*registry.Data(&decal),
			"An unpublished old snapshot must not attach to a reused native address");
		Require(registry.PublishData(&decal, secondGeneration, {}, surface), "The current lifetime must accept its first surface");
		auto replacement = std::make_shared<int>(2);
		Require(!registry.PublishData(&decal, secondGeneration, {}, replacement), "A concurrent surface update must reject a stale snapshot");
		Require(registry.PublishData(&decal, secondGeneration, surface, replacement), "The current snapshot must remain replaceable");
		registry.Release(&decal);
		Require(!registry.PublishData(&decal, secondGeneration, replacement, surface) && registry.Generation(&decal) == 0,
			"Expired lifetime snapshots must not be published");
	}

	void TestSnapshotOwnership()
	{
		TerrainTessellationDecals::ProtectionRegistry<std::shared_ptr<int>, std::shared_ptr<int>> registry;
		int first{}, second{}, left{}, right{};
		auto owner = std::make_shared<int>(7);
		Require(registry.Capture(&first, &left, owner) && registry.Capture(&second, &left, owner), "Collection failed");
		*registry.Data(&first) = std::make_shared<int>(1);
		*registry.Data(&second) = std::make_shared<int>(2);
		unsigned count = 0;
		registry.Visit(&left, [&](const auto& data, size_t sources) { Require(data && sources == 1, "Snapshot association was lost"); ++count; });
		Require(count == 2, "All overlapping decal snapshots must be visible");
		Require(registry.Capture(&second, &right, owner), "Cross-chunk decal collection failed");
		count = 0;
		registry.VisitSingleSource([&](const auto& data, const auto& terrain) {
			Require(*data == 1 && terrain == owner, "Multi-source decals must not be follow candidates");
			++count;
		});
		Require(count == 1, "Only one single-source candidate should remain");
		registry.ObserveOtherSource(&first);
		count = 0;
		registry.VisitSingleSource([&](const auto&, const auto&) { ++count; });
		Require(count == 0, "A decal touching static geometry must not be projected with terrain");
		registry.Visit(&left, [&](const auto&, size_t sources) { Require(sources >= 2, "Mixed-source snapshots must retain native footprint protection"); });
		auto retained = *registry.Data(&first);
		registry.Release(&first);
		Require(!registry.Data(&first) && *retained == 1, "Immutable snapshots must survive native decal destruction");
		Require(registry.Capture(&first, &right, owner) && !*registry.Data(&first), "Reused addresses must not inherit stale surface data");
		registry.Release(&first);
		Require(registry.Capture(&first, &right, owner, false), "Preexisting terrain decals must remain trackable");
		count = 0;
		registry.VisitSingleSource([&](const auto&, const auto&) { ++count; });
		Require(count == 0, "Unobserved original sources must not become eligible after a mode switch");
		registry.Release(&first);
		Require(registry.BeginSourceObservation(&first), "Native initialization must begin source observation");
		registry.ObserveOtherSource(&first);
		Require(registry.Capture(&first, &right, owner), "Nonterrain-first collection must be retained");
		registry.VisitSingleSource([&](const auto&, const auto&) { ++count; });
		Require(count == 0, "Collector ordering must not lose mixed-source protection");
		registry.Release(&first);
		Require(registry.BeginSourceObservation(&first) && registry.Capture(&first, &right, owner, false),
			"A newly observed native lifetime must preserve complete source provenance");
		registry.VisitSingleSource([&](const auto&, const auto&) { ++count; });
		Require(count == 1, "A complete terrain-only lifetime must be eligible to follow");
		registry.Release(&first);
		Require(registry.Capture(&first, &right, owner, false) && registry.BeginSourceObservation(&first), "Existing provenance must remain inspectable");
		count = 0;
		registry.VisitSingleSource([&](const auto&, const auto&) { ++count; });
		Require(count == 0, "Late observation must not upgrade incomplete source provenance");
		Registry limited(2, 4);
		Require(limited.BeginSourceObservation(&first) && limited.BeginSourceObservation(&second), "Unattached observations must be bounded");
		Require(!limited.BeginSourceObservation(&left), "Source observation must enforce its capacity");
		Require(limited.Capture(&first, &left, owner, false), "Observed terrain must remain retainable at capacity");
		limited.ForgetOtherSources();
		Require(limited.Contains(&left) && limited.DecalCount() == 1 && limited.BeginSourceObservation(&second),
			"Discarding unassociated metadata must preserve owned terrain and release capacity");
	}

}

int main()
{
	try {
		TestSurfaces();
		TestSnapshotOwnership();
		TestSnapshotPublication();
		const std::array<float, 4> bounds{ -2048, -2048, 0, 0 };
		Require(TerrainTessellationSurface::RangeIntersects(bounds, 100000, 100000, 0), "Zero range must include every loaded quad");
		Require(TerrainTessellationSurface::RangeIntersects(bounds, -10, -10, 1), "An interior player must admit the quad");
		Require(!TerrainTessellationSurface::RangeIntersects(bounds, 0, 128, 128), "A touching range boundary has no displacement");
		Require(TerrainTessellationSurface::RangeIntersects(bounds, 0, 127, 128), "An intersecting range must admit both terrain and decals");
		Require(!TerrainTessellationSurface::RangeIntersects(bounds, 100, 100, 128), "Range admission must use the circle rather than its bounding square");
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
