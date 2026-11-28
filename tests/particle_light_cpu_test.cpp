#include "Features/LightLimitFix/ParticleLightCache.h"
#include "Features/LightLimitFix/ParticleLightDetection.h"
#include <algorithm>
#include <atomic>
#include <barrier>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <new>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
	std::atomic<std::size_t> allocations = 0;
	bool failAllocation = false;
	void* Allocate(std::size_t bytes)
	{
		if (failAllocation)
			throw std::bad_alloc{};
		++allocations;
		return new std::uint8_t[bytes];
	}
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}
void* operator new[](std::size_t bytes, const char*, int, unsigned, const char*, int) { return Allocate(bytes); }
void* operator new[](std::size_t bytes, std::size_t, std::size_t, const char*, int, unsigned, const char*, int) { return Allocate(bytes); }

namespace RE
{
	struct NiPoint3
	{
		float x = 0, y = 0, z = 0;
		NiPoint3 operator-(const NiPoint3& other) const { return { x - other.x, y - other.y, z - other.z }; }
		float Length() const { return std::sqrt(x * x + y * y + z * z); }
	};
}
namespace globals
{
	struct ShaderCache
	{
		bool enabled = true;
		bool IsEnabled() const { return enabled; }
	} shaderCacheValue;
	auto* shaderCache = &shaderCacheValue;
	namespace features::llf
	{
		struct ParticleLights
		{
			std::uint64_t configVersion = 1;
		} particleLights;
	}
}
constexpr std::uint32_t kParticleLightCacheMaxIdleFrames = 600;
struct LightLimitFix
{
	struct ParticleLightReference
	{
		std::uint64_t configVersion = 1;
		bool valid = true;
	};
	struct ParticleLightCacheEntry
	{
		ParticleLightReference reference;
		std::uint32_t lastSeenFrame = 0;
		unsigned signature = 0, sourceTexturePath = 0, gradientTexturePath = 0;
		std::uint32_t tintResolvedFrame = 0;
	};
	LightLimitFixDetail::ParticleLightCache<int, ParticleLightCacheEntry, std::hash<int>> particleLightsReferences;
	std::mutex particleLightsCacheMutex;
	struct Diagnostics
	{
		std::atomic<std::size_t> cacheEntries = 0;
	} particleLightDiagnostics;
	struct CachedParticleLight
	{
		float grey;
		RE::NiPoint3 position;
		float radius;
	};
	LightLimitFixDetail::ParticleLightDetection<CachedParticleLight> particleLightDetection;
	void PruneParticleLightCache(std::uint32_t frame);
	float CalculateLuminance(const CachedParticleLight& light, RE::NiPoint3& point);
	void AddParticleLightLuminance(RE::NiPoint3& point, int& hits, float& level);
	struct Material
	{
		unsigned sourceTexturePath = 0, greyscaleTexturePath = 0;
	};
	ParticleLightReference Lookup(int key, unsigned signature, const Material* material, bool billboard, std::uint32_t frame, bool& resolve)
	{
		auto& particleLights = globals::features::llf::particleLights;
#include "particle_cache_lookup.h"
		resolve = true;
		return cachedReference.value_or(ParticleLightReference{});
	}
};
#include "particle_cache_prune.h"
#include "particle_detection_read.h"

void TestMaintenance()
{
	using Cache = LightLimitFixDetail::ParticleLightCache<int, int, std::hash<int>>;
	Cache cache;
	cache.Reserve(4, 32768);
	for (int key = 0; key < 32768; ++key)
		cache.Store(key, key);
	cache.Store(32768, 99);
	Require(cache.Size() == 32768 && !cache.Find(32768), "cache must reject new keys at capacity");
	cache.Store(0, 42);
	Require(*cache.Find(0) == 42, "full cache must still replace existing entries");
	cache.Store(0, 0);
	std::vector<unsigned> visits(32768);
	std::size_t totalChecks = 0;
	const auto before = allocations.load();
	for (unsigned frame = 0; frame < 120; ++frame) {
		std::size_t checks = 0;
		cache.Prune(frame, [&](int value) { ++checks; ++visits[value]; return false; });
		Require(checks <= 274, "full-cache maintenance must be distributed over frames");
		const auto firstChecks = checks;
		cache.Prune(frame, [&](int) { ++checks; return false; });
		Require(checks == firstChecks, "repeated reset in one frame must not repeat maintenance");
		totalChecks += checks;
	}
	Require(totalChecks == 32768, "stable cache must visit each entry once per window");
	Require(std::all_of(visits.begin(), visits.end(), [](unsigned count) { return count == 1; }), "maintenance must reach every entry");
	Require(allocations == before, "maintenance must not allocate");
	for (unsigned frame = 120; frame < 240; ++frame)
		cache.Prune(frame, [](int) { return true; });
	Require(cache.Size() == 0, "expiring entries must not reduce the current window's cleanup budget");
	cache.Store(7, 19);
	for (unsigned frame = 240; frame < 360; ++frame)
		cache.Prune(frame, [](int) { return false; });
	Require(cache.Size() == 1 && *cache.Find(7) == 19, "cache must recover after complete eviction");
	try {
		failAllocation = true;
		cache.Store(8, 20);
		Require(false, "injected allocation failure did not run");
	} catch (const std::bad_alloc&) {
		failAllocation = false;
	}
	cache.Store(8, 20);
	for (unsigned frame = 360; frame < 600; ++frame)
		cache.Prune(frame, [](int) { return true; });
	Require(cache.Size() == 0, "failed insertion must not leave a dangling maintenance key");

	Cache churn;
	churn.Reserve(1, 256);
	std::unordered_map<int, int> expected;
	std::minstd_rand random(5);
	for (unsigned frame = 0; frame < 4000; ++frame) {
		for (unsigned insert = 0; insert < 4; ++insert) {
			const int key = random() % 512;
			const int value = random() % 1000;
			if (expected.contains(key) || expected.size() < 256)
				expected[key] = value;
			churn.Store(key, value);
		}
		churn.Prune(frame, [](int value) { return value % 3 == 0; });
		for (auto it = expected.begin(); it != expected.end();) {
			const auto* value = churn.Find(it->first);
			if (!value) {
				Require(it->second % 3 == 0, "maintenance erased an unexpired entry");
				it = expected.erase(it);
			} else {
				Require(*value == it->second, "replacement or rehash corrupted the value");
				++it;
			}
		}
		Require(churn.Size() == expected.size(), "maintenance index and cache diverged");
	}
}

void TestExpiry()
{
	LightLimitFix fixture;
	fixture.particleLightsReferences.Reserve(1, 120);
	for (int key = 0; key < 120; ++key)
		fixture.particleLightsReferences.Store(key, { { 1 }, 0 });
	fixture.particleLightDiagnostics.cacheEntries = 120;
	for (unsigned frame = 481; frame <= 600; ++frame)
		fixture.PruneParticleLightCache(frame);
	Require(fixture.particleLightsReferences.Size() == 120, "idle entries expire only after 600 frames");
	for (unsigned frame = 601; frame <= 720; ++frame)
		fixture.PruneParticleLightCache(frame);
	Require(fixture.particleLightDiagnostics.cacheEntries == 0, "idle expiry and diagnostics must agree");
	for (int key = 0; key < 120; ++key)
		fixture.particleLightsReferences.Store(key, { { 1 }, 721 });
	fixture.particleLightDiagnostics.cacheEntries = 120;
	globals::features::llf::particleLights.configVersion = 2;
	for (unsigned frame = 721; frame <= 840; ++frame)
		fixture.PruneParticleLightCache(frame);
	Require(fixture.particleLightsReferences.Size() == 0, "old configuration entries must retire even when recently seen");
	globals::features::llf::particleLights.configVersion = 1;
	constexpr auto maximumFrame = std::numeric_limits<std::uint32_t>::max();
	for (int key = 0; key < 120; ++key)
		fixture.particleLightsReferences.Store(key, { { 1 }, maximumFrame - 20 });
	fixture.particleLightDiagnostics.cacheEntries = 120;
	for (unsigned frame = 0; frame < 120; ++frame)
		fixture.PruneParticleLightCache(frame);
	Require(fixture.particleLightsReferences.Size() == 120, "frame rollover must not expire fresh entries");
}

void TestCacheValidation()
{
	LightLimitFix fixture;
	fixture.particleLightsReferences.Reserve(1, 120);
	LightLimitFix::ParticleLightCacheEntry entry{ { 1, true }, 9, 23, 45, 67, 10 };
	fixture.particleLightsReferences.Store(3, entry);
	LightLimitFix::Material material{ 45, 67 };
	bool resolve = false;
	fixture.Lookup(3, 23, &material, true, 10, resolve);
	Require(!resolve, "matching billboard cache must reuse tint resolved in this frame");
	Require(fixture.particleLightsReferences.Find(3)->lastSeenFrame == 10, "cache hit must refresh expiry");
	fixture.Lookup(3, 23, &material, false, 11, resolve);
	Require(!resolve, "emitters do not need billboard tint refresh");
	fixture.Lookup(3, 23, &material, true, 11, resolve);
	Require(resolve, "billboard tint must resolve again in a later frame");
	for (unsigned change = 0; change < 4; ++change) {
		auto changed = entry;
		if (change == 0)
			++changed.reference.configVersion;
		if (change == 1)
			++changed.signature;
		if (change == 2)
			++changed.sourceTexturePath;
		if (change == 3)
			++changed.gradientTexturePath;
		fixture.particleLightsReferences.Store(3, changed);
		resolve = false;
		fixture.Lookup(3, 23, &material, true, 10, resolve);
		Require(resolve, "stale configuration, geometry or texture identity must never hit");
		Require(fixture.particleLightsReferences.Size() == 1, "invalid signature must retain its maintenance slot until replaced");
	}
	entry.reference.valid = false;
	fixture.particleLightsReferences.Store(3, entry);
	resolve = false;
	const auto negative = fixture.Lookup(3, 23, &material, true, 11, resolve);
	Require(!resolve && !negative.valid, "negative cache hits must avoid repeating configuration lookup");
}

void TestDetection()
{
	LightLimitFix fixture;
	auto& detection = fixture.particleLightDetection;
	detection.Reserve(1024);
	RE::NiPoint3 target{ 5, 0, 0 };
	int hits = 7;
	float level = 2;
	fixture.AddParticleLightLuminance(target, hits, level);
	Require(hits == 7 && level == 2, "empty publication must preserve engine results");
	const auto before = allocations.load();
	for (unsigned frame = 0; frame < 100; ++frame) {
		detection.Begin(true);
		detection.Add({ 4, { 0, 0, 0 }, 10 });
		detection.Add({ 9, { 100, 0, 0 }, 1 });
		detection.Publish();
		hits = 7;
		level = 2;
		fixture.AddParticleLightLuminance(target, hits, level);
		Require(hits == 8 && level == 5, "detection must preserve falloff and hit accumulation");
	}
	Require(allocations == before, "steady detection publication must reuse both buffers");
	detection.Begin(true);
	detection.Add({ 8, { 0, 0, 0 }, 10 });
	hits = 0;
	level = 0;
	fixture.AddParticleLightLuminance(target, hits, level);
	Require(hits == 1 && level == 3, "readers must see the previous complete list during preparation");
	detection.Publish();
	detection.Begin(false);
	Require(!detection.Collecting(), "disabled detection must skip record construction");
	detection.Publish();
	hits = 0;
	level = 0;
	fixture.AddParticleLightLuminance(target, hits, level);
	Require(hits == 0 && level == 0, "disabled detection must invalidate old records");
	detection.Begin(true);
	detection.Add({ 4, { 0, 0, 0 }, 10 });
	detection.Publish();
	globals::shaderCache->enabled = false;
	fixture.AddParticleLightLuminance(target, hits, level);
	Require(hits == 0 && level == 0, "shader disable must still bypass detection");
	globals::shaderCache->enabled = true;
	detection.Begin(true);
	detection.Publish();
	fixture.AddParticleLightLuminance(target, hits, level);
	Require(hits == 0 && level == 0, "empty frame must invalidate old records");
}

void TestConcurrentPublication()
{
	LightLimitFixDetail::ParticleLightDetection<unsigned> detection;
	detection.Reserve(1024);
	std::atomic<bool> failed = false;
	std::atomic<unsigned> reads = 0, populatedReads = 0;
	constexpr unsigned publicationCount = 2000;
	std::barrier publication(5);
	std::vector<std::jthread> readers;
	for (unsigned thread = 0; thread < 4; ++thread) {
		readers.emplace_back([&] {
			for (unsigned frame = 1; frame < publicationCount; ++frame) {
				publication.arrive_and_wait();
				unsigned generation = 0, count = 0;
				detection.Read([&](unsigned value) {
					if (count && generation != value)
						failed = true;
					generation = value;
					++count;
				});
				if (count && count != 1024)
					failed = true;
				if (count)
					++populatedReads;
				++reads;
			}
		});
	}
	for (unsigned frame = 1; frame < publicationCount; ++frame) {
		detection.Begin(frame % 5 != 0);
		if (detection.Collecting()) {
			for (unsigned light = 0; light < 1024; ++light)
				detection.Add(frame);
		}
		publication.arrive_and_wait();
		detection.Publish();
	}
	readers.clear();
	Require(reads == (publicationCount - 1) * 4 && populatedReads > 0, "all readers must exercise publication and reuse");
	Require(!failed, "concurrent readers must see only complete, coherent publications");
}

int main()
{
	try {
		TestMaintenance();
		TestExpiry();
		TestCacheValidation();
		TestDetection();
		TestConcurrentPublication();
		std::cout << "Particle-light maintenance and detection checks passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
