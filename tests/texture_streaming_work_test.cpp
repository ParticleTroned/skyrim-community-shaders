#include "Features/TextureStreaming/MaterialDemandCache.h"
#include "Features/TextureStreaming/RestorationQueue.h"
#include "Features/TextureStreaming/WorkSchedule.h"
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>

using namespace StreamingTextures;
static void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}

static void CheckRanking()
{
	constexpr std::size_t capacity = 64;
	RestorationQueue<capacity> queue;
	std::map<std::uint64_t, RestorationPriority> reference;
	std::mt19937 random(42941);
	std::uint64_t now = 10000, epoch = 1;
	queue.Begin(epoch);
	for (unsigned operation = 0; operation < 40000; ++operation) {
		if (operation % 997 == 0) {
			queue.Begin(++epoch);
			reference.clear();
		}
		if (operation % 313 == 0)
			now = random() % 10000;
		else
			now += random() % 100;
		const auto serial = 1 + random() % 160;
		RestorationPriority candidate{ random() % 4, (random() % 100) / 10.0, random() % (now + 5000), 0, serial };
		if (operation % 107 == 0)
			candidate.urgency = std::numeric_limits<double>::quiet_NaN();
		if (operation % 47 == 0)
			candidate.waitingSince = UINT64_MAX - 100;
		if (!candidate.kind) {
			queue.Forget(serial);
			reference.erase(serial);
		} else {
			queue.Observe(candidate, now);
			if (!reference.contains(serial) && reference.size() == capacity) {
				auto worst = reference.begin();
				for (auto it = reference.begin(); it != reference.end(); ++it)
					if (worst->second.BetterThan(it->second, now))
						worst = it;
				if (candidate.BetterThan(worst->second, now))
					reference.erase(worst);
			}
			if (reference.contains(serial) || reference.size() < capacity)
				reference[serial] = candidate;
		}
		std::optional<RestorationPriority> best;
		for (const auto& [id, priority] : reference) {
			Require(queue.Observed(id), "Heap membership diverged after update, removal or eviction");
			if (!best || priority.BetterThan(*best, now))
				best = priority;
		}
		const auto actual = queue.Best(now);
		Require(queue.Size() == reference.size() && actual.has_value() == best.has_value() &&
					(!best || best->serial == actual->serial),
			"Indexed priority selection changed aging, urgency or bounded eviction");
	}
}

static void CheckDemandReuse()
{
	MaterialDemandCache cache;
	const auto* geometry = reinterpret_cast<const RE::BSGeometry*>(std::uintptr_t{ 0x10000 });
	unsigned computes = 0;
	const auto compute = [&] { MaterialDemand sample; sample.edge = ++computes; sample.valid = true; return sample; };
	cache.Get(geometry, false, compute);
	cache.Get(geometry, false, compute);
	Require(computes == 2, "Demand was reused outside renderer ownership");
	{
		const MaterialDemandCache::Update owned(cache);
		for (unsigned slot = 0; slot < 32; ++slot)
			Require(cache.Get(geometry, false, compute).edge == 3, "Material slots did not share demand");
		cache.Get(geometry, true, compute);
		Require(computes == 4, "Actor and static ownership shared a contract");
		cache.Invalidate();
		cache.Get(geometry, true, compute);
		Require(computes == 5, "Publication/inventory invalidation retained a stale snapshot");
		for (std::uintptr_t key = 1; key < 2000; ++key) {
			const auto* next = reinterpret_cast<const RE::BSGeometry*>(key * 16);
			Require(cache.Get(next, false, [&] { MaterialDemand result; result.edge = static_cast<double>(key); return result; }).edge == key,
				"A cache collision reused a different geometry");
		}
	}
	const auto before = computes;
	cache.Get(geometry, true, compute);
	Require(computes == before + 1, "A renderer scope retained usable demand after exit");
	{
		const MaterialDemandCache::Update nextFrame(cache);
		cache.Get(geometry, true, compute);
		Require(computes == before + 2, "A new update reused old camera/material demand");
	}
}

static void CheckUnchangedPriorities()
{
	RestorationQueue<2> queue;
	const RestorationPriority older{ 2, 1, 1, 0, 1 }, newer{ 2, 8, 1000, 0, 2 };
	queue.Begin(1);
	queue.Observe(older, 4000);
	queue.Observe(newer, 4000);
	Require(queue.Best(4000)->serial == 2, "Fixture did not exercise unaged urgency");
	queue.Begin(1);
	queue.Observe(older, 5001);
	Require(queue.Observed(1) && !queue.Observed(2) && queue.Best(5001)->serial == 1,
		"An unchanged priority lost observation freshness or age promotion");
	queue.Begin(2);
	RestorationPriority changed{ 2, std::numeric_limits<double>::quiet_NaN(), 0, 0, 1 };
	queue.Observe(changed, 6000);
	queue.Observe({ 2, 2, 0, 0, 2 }, 6000);
	changed.urgency = 1;
	queue.Observe(changed, 6000);
	Require(queue.Best(6000)->serial == 2, "A non-finite urgency update was treated as unchanged");
}

static void CheckWorkLimits()
{
	FrameWorkBudget budget;
	budget.Begin();
	budget.Consume(FrameWorkBudget::TransferBytes - 32);
	Require(budget.remainingBytes == 32, "Transfers received separate per-job allowances");
	budget.Consume(64);
	Require(!budget.remainingBytes, "Transfer accounting underflowed");
	budget.Begin(FrameWorkBudget::Clock::now() - std::chrono::seconds(1));
	Require(!budget.Available(), "Expired owner budget admitted background work");
	Require(!TextureStreamingPolicy::ReductionAdmissionFull(20000, 4, 0) &&
				TextureStreamingPolicy::ReductionAdmissionFull(510, 2, 512) &&
				TextureStreamingPolicy::ReductionAdmissionFull(600, 0, 512),
		"Automatic or explicit admission lost pending/lowered-limit semantics");
	std::optional<int> active = 1, pending = 2;
	try {
		VisitTransaction(active, pending, [&] { Require(*active == 2 && *pending == 1, "Queued owner was not selected"); throw std::runtime_error("cancel"); });
	} catch (const std::runtime_error&) {}
	Require(*active == 1 && *pending == 2, "A failed queued operation lost transaction ownership");

	WorkSchedule schedule;
	DemandContext demand;
	demand.eyeCount = 2;
	demand.frame = 10;
	demand.sampledAtMs = 10000;
	for (auto& eye : demand.eyes)
		eye = { 1000, 1200, 1000, 1200, 1, 1, 0 };
	int root = 0;
	schedule.Update(InventoryWork::Active, 10000);
	Require(!schedule.DeferUnchangedActive(10000, 10, demand, 1, 1, &root, false), "First active inventory was skipped");
	schedule.Begin(10000);
	schedule.Complete(10001);
	demand.sampledAtMs = 10251;
	const auto checkpoint = schedule;
	Require(schedule.DeferUnchangedActive(10251, 10, demand, 1, 1, &root, false) && schedule.nextScanMs == 11000,
		"Stable discovery did not rest within its bounded refresh");
	Require(!schedule.DeferUnchangedActive(10251, 10, demand, 1, 2, &root, false), "New resources were hidden by stable discovery");
	schedule = checkpoint;
	Require(!schedule.DeferUnchangedActive(10251, 10, demand, 1, 1, &root, true), "Pending work deferred discovery");
	schedule = checkpoint;
	demand.positions[1][0] = 64;
	Require(!schedule.DeferUnchangedActive(10251, 10, demand, 1, 1, &root, false), "Second-eye movement reused stable discovery");
	schedule = checkpoint;
	demand.positions[1][0] = 0;
	demand.sampledAtMs = 11000;
	Require(!schedule.DeferUnchangedActive(11000, 10, demand, 1, 1, &root, false), "Stable discovery hid unknown scene changes indefinitely");
}

static void CheckPausedInventoryTiming()
{
	WorkSchedule schedule;
	schedule.Update(InventoryWork::Active, 1000);
	schedule.Begin(1000);
	schedule.Pause(1100);
	schedule.Pause(2100);
	schedule.Resume(21100);
	Require(schedule.running && schedule.startedAtMs == 21000 && schedule.Due(21100),
		"Repeated pause lost progress or restarted the pause clock");
	schedule.Complete(21200);
	Require(schedule.lastDurationMs == 200 && schedule.nextScanMs == 21450,
		"Render pause counted as inventory work and delayed discovery");
	schedule.Pause(21300);
	schedule.Resume(21350);
	Require(schedule.Due(21350), "An idle resumption retained its discovery delay");
	schedule.Begin(22000);
	schedule.Pause(22100);
	schedule.Resume(22050);
	schedule.Complete(22100);
	Require(schedule.lastDurationMs == 50, "Clock rollback underflowed resumed scan timing");
	schedule.Begin(UINT64_MAX - 1000);
	schedule.Pause(UINT64_MAX - 900);
	schedule.Resume(UINT64_MAX - 10);
	Require(schedule.startedAtMs == UINT64_MAX - 110, "Resume adjustment overflowed its time domain");
	schedule.Reset(30000);
	schedule.Begin(30000);
	schedule.Resume(30100);
	schedule.Complete(30200);
	Require(schedule.lastDurationMs == 200, "Reset retained a pause from an earlier inventory");
}

int main()
{
	try {
		CheckRanking();
		CheckUnchangedPriorities();
		CheckDemandReuse();
		CheckWorkLimits();
		CheckPausedInventoryTiming();
		std::cout << "PASS: indexed ranking oracle, scoped demand reuse, work budgets and bounded stable discovery\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
