#include "Features/TerrainTessellation/TerrainTessellationDecalProtection.h"

#include <atomic>
#include <cstdio>
#include <latch>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace RE
{
	struct BSShaderProperty
	{
		enum class EShaderPropertyFlag
		{
			kMultiTextureLandscape
		};
		struct Flags
		{
			bool terrain = false;
			bool all(EShaderPropertyFlag) const { return terrain; }
		} flags;
	};
	struct BSGeometry
	{
		struct Data
		{
			std::shared_ptr<BSShaderProperty> shaderProperty = std::make_shared<BSShaderProperty>();
		} data;
		const Data& GetGeometryRuntimeData() const { return data; }
	};
	using BSTriShape = BSGeometry;
	struct BSTempEffectSimpleDecal
	{};
	template <class T>
	struct NiPointer
	{
		T* pointer;
		explicit NiPointer(T* pointer) noexcept : pointer(pointer) {}
	};
}

using namespace TerrainTessellationDecals;
struct Surface
{};
struct State
{
	std::mutex mutex;
	ProtectionRegistry<RE::NiPointer<RE::BSGeometry>, std::shared_ptr<const Surface>> registry;
	SourceObservation* observations = nullptr;
	std::atomic_bool observing{ false };
	std::atomic_bool failed{ false }, retirementPending{ false };
	std::atomic_size_t trackedDecals{ 0 }, protectedQuads{ 0 };
};
State* state = nullptr;
void Fail(const char*) noexcept { state->failed.store(true); }
void CaptureSurface(RE::BSTempEffectSimpleDecal*) noexcept {}
#include "terrain_decal_capture_under_test.h"
#include "terrain_decal_initialize_under_test.h"

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}

RE::BSTriShape terrain, other;
void NonTerrain(RE::BSTempEffectSimpleDecal* decal) { Capture(decal, &other); }

void TestCollection()
{
	State storage;
	state = &storage;
	terrain.data.shaderProperty->flags.terrain = true;
	InitializeHook::original = NonTerrain;
	RE::BSTempEffectSimpleDecal decal;
	for (unsigned index = 0; index < 5000; ++index) {
		InitializeHook::thunk(&decal);
		Release(&decal);
	}
	Require(!storage.registry.DecalCount() && !storage.registry.AssociationCount() && !storage.observing.load(),
		"Non-terrain decals must not retain registry entries or initialization observations");

	InitializeHook::original = [](auto* value) { Capture(value, &terrain); };
	InitializeHook::thunk(&decal);
	Require(storage.registry.Contains(&terrain) && storage.registry.DecalCount() == 1,
		"Terrain decals must remain protected even while tessellation is disabled");
	unsigned followers = 0;
	storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
	Require(followers == 1, "Fully observed single-terrain decals must remain eligible to follow after activation");
	RE::BSTempEffectSimpleDecal unrelated;
	InitializeHook::original = NonTerrain;
	InitializeHook::thunk(&unrelated);
	Require(storage.registry.DecalCount() == 1 && !storage.observations,
		"Unrelated decals must not add registry entries or retain initialization observations");
	Release(&decal);
	Require(storage.retirementPending.load() && storage.registry.Contains(&terrain),
		"Destroyed decals must retain terrain until the frame boundary");
	while (!storage.registry.TakeRetired().empty()) {}

	for (bool otherFirst : { false, true }) {
		InitializeHook::original = otherFirst ? +[](RE::BSTempEffectSimpleDecal* value) { Capture(value, &other); Capture(value, &terrain); } :
		                                        +[](RE::BSTempEffectSimpleDecal* value) { Capture(value, &terrain); Capture(value, &other); };
		InitializeHook::thunk(&decal);
		followers = 0;
		storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
		Require(!followers, "Mixed sources must reject decal following in either collection order");
		Release(&decal);
		while (!storage.registry.TakeRetired().empty()) {}
	}
	Capture(&decal, &terrain);
	followers = 0;
	storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
	Require(!followers && storage.registry.Contains(&terrain), "Unobserved initialization must retain conservative terrain protection");
}

void TestNestedInitialization()
{
	State storage;
	state = &storage;
	RE::BSTempEffectSimpleDecal parent, child;
	{
		SourceLifetime outer(&parent);
		Capture(&parent, &other);
		{
			SourceLifetime inner(&child);
			Capture(&child, &terrain);
			Capture(&parent, &terrain);
		}
		Require(SourceObservation::Find(storage.observations, &parent) && !SourceObservation::Find(storage.observations, &child),
			"Nested initialization must restore its parent's observation");
	}
	unsigned followers = 0;
	storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
	Require(followers == 1 && !storage.observations && !storage.observing.load(), "Nested decals must retain independent provenance");
	try {
		SourceLifetime scope(&parent);
		throw std::runtime_error("native failure");
	} catch (const std::runtime_error&) {}
	Require(!storage.observations && !storage.observing.load(), "Exceptions must not leave dangling initialization observations");
	{
		SourceLifetime scope(&parent);
		Fail("collection failed while initialization was active");
	}
	Require(!storage.observations && !storage.observing.load(), "Protection failure must still retire live observations under the registry lock");
}

void TestCrossThreadSources()
{
	State storage;
	state = &storage;
	RE::BSTempEffectSimpleDecal decal;
	InitializeHook::original = [](auto* value) {
		std::jthread collector([&] { Capture(value, &other); });
		collector.join();
		Capture(value, &terrain);
	};
	InitializeHook::thunk(&decal);
	unsigned followers = 0;
	storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
	Require(!followers && storage.registry.Contains(&terrain),
		"Non-terrain sources collected on another thread must disqualify following");
}

void TestOverlappingInitialization()
{
	State storage;
	state = &storage;
	RE::BSTempEffectSimpleDecal first, second;
	std::latch firstLinked(1), secondLinked(1), firstFinished(1);
	std::jthread producer([&] {
		{
			SourceLifetime observation(&first);
			firstLinked.count_down();
			secondLinked.wait();
			Capture(&first, &terrain);
		}
		firstFinished.count_down();
	});
	firstLinked.wait();
	{
		SourceLifetime observation(&second);
		secondLinked.count_down();
		firstFinished.wait();
		Capture(&second, &other);
		Capture(&second, &terrain);
	}
	producer.join();
	unsigned followers = 0;
	storage.registry.VisitSingleSource([&](const auto&, const auto&) { ++followers; });
	Require(followers == 1 && storage.registry.DecalCount() == 2 && !storage.observations && !storage.observing.load(),
		"Overlapping initialization must unlink in either order without mixing provenance");
}

int main()
try {
	TestCollection();
	TestNestedInitialization();
	TestCrossThreadSources();
	TestOverlappingInitialization();
	std::puts("Idle decal admission, mixed sources, nested initialization and retained terrain protection passed");
	return 0;
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
