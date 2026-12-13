#include "Features/TextureStreaming/ConsumerInventory.h"
#include "Features/TextureStreaming/Diagnostics.h"
#include "Features/TextureStreaming/Policy.h"
#include "Features/TextureStreaming/RestorationPriority.h"
#include "Features/TextureStreaming/RestorationQueue.h"
#include "Features/TextureStreaming/WorkSchedule.h"
#include "commonlib_d3d_bridge_fake.h"
#include <array>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Policy = TextureStreamingPolicy;
using Block = StreamingTextures::Diagnostics::Block;
std::uint64_t clockNow = 10000;
std::uint64_t GetTickCount64() { return clockNow; }
namespace StreamingTextures
{
	struct Origin
	{
		bool protectedConsumer = false;
		unsigned requiredCategories = 0;
	};
	bool ReadOrigin(void*, Origin&) { return false; }
	namespace LoadHooks
	{
		struct RememberedSize
		{
			int full;
			unsigned drop, categories;
			std::uint64_t hash, bytes;
		};
		void Remember(const std::string&, const RememberedSize&) {}
	}
}
struct Memory
{
	static Memory& Get()
	{
		static Memory value;
		return value;
	}
	bool reserve = true;
	static inline bool fits = true;
	struct Snapshot
	{
		struct
		{
			std::uint64_t Budget = 8192 * Policy::MiB, CurrentUsage = 1024 * Policy::MiB;
		} local;
		std::uint64_t pendingBytes = 0, recoveryDemandBytes = 0, generation = 1, sequence = 1;
		bool priorityWork = false, fresh = true;
		bool Fresh(std::uint64_t) const { return fresh; }
	};
	Snapshot observed;
	bool lastUrgent = false;
	bool TryReserveStreaming(void*, std::uint64_t, bool, bool, std::uint64_t, bool urgent, Snapshot* observation)
	{
		lastUrgent = urgent;
		*observation = observed;
		return reserve;
	}
	static bool StreamingFits(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, bool, bool, bool, std::uint64_t, std::uint64_t, bool) { return fits; }
};
namespace globals::d3d
{
	inline void* device = nullptr;
}
namespace StreamingTextures
{
	inline bool concurrent = false;
	bool SupportsConcurrentCreation(void*) { return concurrent; }
}
struct DevicePointer
{
	void* value = nullptr;
	void* Get() const { return value; }
	explicit operator bool() const { return value != nullptr; }
	DevicePointer& operator=(void* pointer)
	{
		value = pointer;
		return *this;
	}
};
enum class ReadKind
{
	Restore,
	ValidateSource
};
struct ReadRequest
{
	std::uint64_t serial = 0, epoch = 0;
	std::string path;
	int full = 0;
	unsigned drop = 0;
	ReadKind kind = ReadKind::Restore;
	bool preparationReservation = false, sourceValidated = false, queuedBehindUpload = false;
	DevicePointer device;
	void* copySource = nullptr;
	int view = 0;
	unsigned sourceDrop = 0;
};
struct Engine
{
	void* texture = nullptr;
	void* resourceView = nullptr;
	bool UAV = false;
} engine;
struct Source
{
	Engine* rendererTexture = &engine;
} source;
struct TextureStreaming
{
	struct State
	{
		using Deadline = std::chrono::steady_clock::time_point;
		enum class Selection
		{
			Reduced,
			Full,
			Preview
		};
		struct Record
		{
			Source* source = &::source;
			Engine* engine = &::engine;
			void* current = nullptr;
			void* currentView = nullptr;
			bool previewProtected = false, loadLifetime = false, sourceValidated = false, protectedConsumer = false;
			std::uint64_t headerHash = 0, fileBytes = 0, stableSince = 0, retryAfter = 0, restorationWaitingSince = 0;
			std::uint64_t rejectedSourceEpoch = 0;
			Policy::AdmissionRetry admissionRetry;
			Policy::RestorationHold restorationHold;
			unsigned cappedDrop = 0, rememberedDrop = 0, distanceDrop = 0, drop = 0, desired = 0, candidateDrop = 0, target = 0, demand = 0, visits = 0;
			double restorationUrgency = 0;
			StreamingTextures::ConsumerInventory<int> consumers{ { 1 }, {}, 1, 1 };
			int full = 0, view = 0;
			std::string path = "textures/test.dds";
			std::array<std::uint64_t, 4> bytes{ 1024, 256, 64, 16 };
		};
		struct Transaction
		{
			bool published = false;
			bool retirementFailed = false;
			struct
			{
				ReadRequest request;
			} payload;
		};
		struct Reader
		{
			ReadRequest request;
			void Start(ReadRequest value) { request = std::move(value); }
		} reader;
		struct
		{
			unsigned reserveMiB = 1024;
			bool retryOnHeadroom = true, urgentRestores = true, adaptiveRestoreHold = true;
			std::size_t maximumReducedTextures = Policy::DefaultReducedTextures;
		} options;
		bool reading = false, enabled = true;
		std::uint64_t readingSerial = 0;
		StreamingTextures::RestorationQueue<Policy::RestorationQueueCapacity> restorations;
		std::optional<Transaction> transaction;
		std::optional<bool> concurrentCreation;
		std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingRetirements> retirements;
		std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingUploads> uploads;
		Memory::Snapshot memory;
		Policy::Pressure pressure;
		StreamingTextures::Diagnostics diagnostics;
		StreamingTextures::WorkSchedule workSchedule;
		std::unordered_map<std::uint64_t, Record> records;
		std::unordered_set<std::uint64_t> reducedRecords;
		std::vector<int> frontier;
		std::uint64_t epoch = 1, completeScan = 1, reducedCursor = 0, selectionCursor = 0, admissionDeferrals = 0;
		std::size_t learningRemaining = 0;
		std::string detail;
		Deadline demandCompletesAt = Deadline::min();
		unsigned Demand(Record& record)
		{
			++record.visits;
			if (demandCompletesAt != Deadline::min())
				std::this_thread::sleep_until(demandCompletesAt);
			return record.demand;
		}
		unsigned Target(const Record& record, unsigned) const { return record.target; }
		void Defer(Block block, const Record&) { diagnostics.Defer(block); }
		void Fail(std::string value) { detail = std::move(value); }
		bool HasRetirements() const;
		bool RetirementBackpressure() const;
		bool IsRetiring(std::uint64_t serial) const;
		std::size_t PendingReductions() const;
		std::optional<StreamingTextures::RestorationPriority> EvaluateCandidate(std::uint64_t, Record&, Selection);
		void Select(Deadline, Selection);
	};
};
#include "streaming_retirement_policy_under_test.h"
#include "streaming_select_under_test.h"

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
void CheckPreparationAdmission()
{
	using State = TextureStreaming::State;
	using Selection = State::Selection;
	for (const bool reserve : { false, true }) {
		State state;
		state.concurrentCreation = true;
		globals::d3d::device = &engine;
		Memory::Get().reserve = reserve;
		state.workSchedule.mode = StreamingTextures::InventoryWork::Active;
		auto& record = state.records[42];
		record.drop = 2;
		record.target = record.demand = 0;
		state.reducedRecords.insert(42);
		state.Select(State::Deadline::max(), Selection::Reduced);
		Require(state.reading == reserve && state.reader.request.preparationReservation == reserve,
			"Worker preparation bypassed peak-allocation admission");
		if (reserve)
			Require(state.reader.request.device && state.reader.request.sourceDrop == 2,
				"Required restoration did not receive immutable worker creation metadata");
	}
	Memory::Get().reserve = true;
	globals::d3d::device = nullptr;
}

void CheckMemoryRetryAndHold()
{
	using State = TextureStreaming::State;
	State state;
	auto& record = state.records[42];
	record.drop = 2;
	state.reducedRecords.insert(42);
	state.memory.pendingBytes = 512 * Policy::MiB;
	Memory::fits = false;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(record.admissionRetry.afterMs == clockNow + 1000 && !record.retryAfter, "Memory deferral reused the source failure deadline");
	Memory::fits = true;
	++state.memory.sequence;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(!state.reading, "A new budget sample retried without capacity improving");
	state.memory.pendingBytes = 0;
	record.retryAfter = clockNow + 10000;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(!state.reading, "Freed memory bypassed source failure backoff");
	record.retryAfter = 0;
	state.options.retryOnHeadroom = false;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(!state.reading, "Disabled early retry still bypassed the wait");
	state.options.retryOnHeadroom = true;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(state.reading, "Freed pending capacity did not retry required restoration");

	State held;
	auto& restored = held.records[42];
	restored.desired = restored.target = restored.demand = 2;
	restored.restorationHold.Published(2, 0, clockNow - 4000);
	held.workSchedule.mode = StreamingTextures::InventoryWork::Active;
	held.Select(State::Deadline::max(), State::Selection::Full);
	Require(!held.reading && held.diagnostics.lastBlock == Block::RestoredDetailHold, "Settled distance demand bypassed restored detail protection");
	restored.cappedDrop = 1;
	held.Select(State::Deadline::max(), State::Selection::Full);
	Require(held.reading && held.reader.request.drop == 1 && restored.desired == 2 && !restored.stableSince,
		"A cap bypassed the distance hold or restarted demand settling");
	held.reading = false;
	held.readingSerial = 0;
	restored.cappedDrop = 0;
	held.options.adaptiveRestoreHold = false;
	held.Select(State::Deadline::max(), State::Selection::Full);
	Require(held.reading, "Disabling the hold failed to restore ordinary selection");
	held.reading = false;
	held.readingSerial = 0;
	held.options.adaptiveRestoreHold = true;
	const auto savedClock = clockNow;
	clockNow = restored.restorationHold.restoredAtMs + Policy::MaximumRestorationHoldMs;
	held.Select(State::Deadline::max(), State::Selection::Full);
	Require(held.reading && held.reader.request.drop == 2 && !restored.stableSince,
		"Hold expiry added another settling delay to already stable demand");
	clockNow = savedClock;

	State atomic;
	atomic.concurrentCreation = true;
	auto& urgent = atomic.records[42];
	urgent.drop = 2;
	urgent.restorationUrgency = 2;
	atomic.reducedRecords.insert(42);
	Memory::Get().reserve = false;
	Memory::Get().observed = atomic.memory;
	Memory::Get().observed.pendingBytes = 1024 * Policy::MiB;
	Memory::Get().observed.sequence = 99;
	atomic.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(Memory::Get().lastUrgent && urgent.admissionRetry.sequence == 99 &&
				urgent.admissionRetry.headroom == 6144 * Policy::MiB,
		"Concurrent preparation lost urgency or the actual rejecting observation");
	Memory::Get().reserve = true;
	atomic.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(!atomic.reading, "Older discovery observation immediately retried an atomic denial");
	Memory::Get() = {};
}
void CheckSourceIdentity()
{
	using State = TextureStreaming::State;
	for (const bool unorderedAccess : { false, true }) {
		State state;
		auto& record = state.records[42];
		record.drop = 2;
		state.reducedRecords.insert(42);
		engine.UAV = unorderedAccess;
		engine.resourceView = unorderedAccess ? nullptr : &state;
		state.Select(State::Deadline::max(), State::Selection::Reduced);
		Require(!state.reading && !record.visits && !state.restorations.Size() &&
					state.diagnostics.lastBlock == Block::SourceChanged,
			"Changed SRV or UAV entered demand evaluation or preparation");
	}
	engine = {};
}

void CheckPreparationOverlap()
{
	using State = TextureStreaming::State;
	const auto unlimited = State::Deadline::max();
	State restore;
	restore.transaction.emplace().payload.request.serial = 55;
	restore.records[55].drop = 2;
	restore.records[42].drop = 2;
	restore.reducedRecords.insert(42);
	restore.Select(unlimited, State::Selection::Reduced);
	Require(restore.reading && restore.readingSerial == 42 && restore.reader.request.queuedBehindUpload && restore.transaction->payload.request.serial == 55,
		"An active upload prevented one unrelated preparation or was overwritten");
	const auto visits = restore.records.at(42).visits;
	restore.Select(unlimited, State::Selection::Reduced);
	Require(restore.reader.request.serial == 42 && restore.records.at(42).visits == visits,
		"A second preparation replaced the pending job");
	State reduction;
	reduction.transaction.emplace().payload.request.serial = 55;
	reduction.records[55].drop = 2;
	auto& record = reduction.records[42];
	record.desired = record.target = record.demand = 1;
	record.sourceValidated = true;
	reduction.Select(unlimited, State::Selection::Full);
	Require(reduction.reading && reduction.reader.request.sourceValidated &&
				reduction.transaction->payload.request.serial == 55,
		"Owner-creation fallback overwrote the active upload or revalidated a known header");
	State capped;
	capped.transaction.emplace().payload.request.serial = 55;
	capped.transaction->payload.request.kind = ReadKind::ValidateSource;
	auto& candidate = capped.records[42];
	candidate.desired = candidate.target = candidate.demand = 1;
	capped.records[55].drop = 0;
	capped.options.maximumReducedTextures = 512;
	for (unsigned id = 0; id < capped.options.maximumReducedTextures - 1; ++id)
		capped.reducedRecords.insert(id + 100);
	Require(!capped.EvaluateCandidate(42, candidate, State::Selection::Full) && capped.diagnostics.lastBlock == Block::ReducedLimit,
		"An overlapping reduction bypassed the reduced-texture count limit");
	capped.options.maximumReducedTextures = 1024;
	Require(capped.EvaluateCandidate(42, candidate, State::Selection::Full).has_value(),
		"Increasing the admission limit did not admit a pending reduction");
	capped.options.maximumReducedTextures = 128;
	candidate.drop = 2;
	candidate.target = candidate.demand = 0;
	Require(capped.EvaluateCandidate(42, candidate, State::Selection::Full).has_value(),
		"Lowering the admission limit blocked required restoration of an existing reduction");
}

void CheckRetainedPriorities()
{
	using State = TextureStreaming::State;
	const auto unlimited = State::Deadline::max();
	for (const bool reduction : { true, false }) {
		State state;
		for (unsigned id = 1; id <= 128; ++id) {
			auto& record = state.records[id];
			record.drop = record.target = record.demand = 2;
			state.reducedRecords.insert(id);
		}
		const std::vector<std::uint64_t> order(state.reducedRecords.begin(), state.reducedRecords.end());
		const auto overdue = order[64], recent = order.front();
		auto& older = state.records.at(overdue);
		older.target = older.demand = 0;
		older.restorationWaitingSince = 1;
		older.restorationUrgency = 1;
		state.reading = true;
		state.Select(unlimited, State::Selection::Reduced);
		state.Select(unlimited, State::Selection::Reduced);
		Require(older.visits == 1 && state.restorations.Size() == 1,
			"Busy preparation prevented bounded discovery or lost a required candidate");
		auto& newer = state.records.at(recent);
		newer.drop = reduction ? 1 : 2;
		newer.desired = newer.target = newer.demand = reduction ? 2 : 0;
		newer.restorationUrgency = 64;
		state.reading = false;
		state.Select(unlimited, State::Selection::Reduced);
		Require(state.reading && state.reader.request.serial == overdue,
			"A different batch bypassed a known overdue required restore");
		const auto activeVisits = older.visits;
		state.Select(unlimited, State::Selection::Reduced);
		Require(older.visits == activeVisits, "Discovery reevaluated the active preparation serial");
	}
	State stale;
	stale.records[42].drop = 2;
	stale.records[42].target = stale.records[42].demand = 2;
	stale.reducedRecords.insert(42);
	stale.restorations.Begin(stale.epoch);
	stale.restorations.Observe({ 2, 64, 1, 0, 42 }, GetTickCount64());
	stale.Select(unlimited, State::Selection::Reduced);
	Require(!stale.reading && stale.restorations.Size() == 0, "Stale required demand was dispatched");
	stale.restorations.Observe({ 2, 64, 1, 0, 99 }, GetTickCount64());
	++stale.epoch;
	stale.Select(unlimited, State::Selection::Reduced);
	Require(stale.restorations.Size() == 0, "A new epoch retained old restoration priorities");
	StreamingTextures::RestorationQueue<2> bounded;
	bounded.Observe({ 1, 64, 1, 0, 1 }, 10000);
	bounded.Observe({ 2, 1, 9000, 0, 2 }, 10000);
	bounded.Observe({ 2, 1, 1, 0, 3 }, 10000);
	Require(bounded.Size() == 2 && bounded.Best(10000)->serial == 3,
		"Bounded priorities evicted required aging or exceeded capacity");
	State pressure;
	pressure.records[42].drop = 2;
	pressure.reducedRecords.insert(42);
	pressure.reading = true;
	Memory::fits = false;
	pressure.Select(unlimited, State::Selection::Reduced);
	Require(pressure.records.at(42).retryAfter == 0 && pressure.admissionDeferrals == 0,
		"Discovery behind active work imposed an admission cooldown");
	pressure.reading = false;
	pressure.uploads[0].emplace().payload.request.serial = 99;
	pressure.Select(unlimited, State::Selection::Reduced);
	Require(pressure.records.at(42).admissionRetry.afterMs == 0 && pressure.admissionDeferrals == 0,
		"GPU overlap imposed an admission cooldown before memory retirement");
	pressure.uploads[0].reset();
	pressure.Select(unlimited, State::Selection::Reduced);
	Require(pressure.records.at(42).admissionRetry.afterMs == 11000 && pressure.admissionDeferrals == 1,
		"Actual idle admission lost its memory cooldown");
	Memory::fits = true;
}

void CheckExpandedAdmissions()
{
	using State = TextureStreaming::State;
	State state;
	state.options.maximumReducedTextures = Policy::MaximumReducedTextures;
	for (unsigned id = 1; id <= Policy::MaximumReducedTextures; ++id) {
		state.records[id].drop = 2;
		state.reducedRecords.insert(id);
	}
	const std::vector<std::uint64_t> order(state.reducedRecords.begin(), state.reducedRecords.end());
	const auto urgent = order.back();
	state.records.at(urgent).previewProtected = true;
	state.reading = true;
	for (unsigned pass = 0; pass < Policy::MaximumReducedTextures / 64; ++pass) {
		state.Select(State::Deadline::max(), State::Selection::Reduced);
		unsigned visits = 0;
		for (const auto& [id, record] : state.records)
			visits += record.visits;
		Require(visits == (pass + 1) * 64 && state.restorations.Size() <= Policy::RestorationQueueCapacity,
			"Expanded admission changed per-pass discovery or priority storage bounds");
	}
	for (const auto& [id, record] : state.records)
		Require(record.visits == 1, "Expanded reduced inventory skipped or repeated a record before completing discovery");
	Require(state.restorations.Size() == Policy::RestorationQueueCapacity, "Expanded inventory did not saturate the bounded priority queue");
	state.reading = false;
	state.Select(State::Deadline::max(), State::Selection::Reduced);
	Require(state.reading && state.reader.request.serial == urgent && state.reader.request.kind == ReadKind::Restore,
		"Saturated priority storage lost an urgent restore beyond its initial capacity");
}

void CheckRescanAndRejectedSources()
{
	using State = TextureStreaming::State;
	State state;
	state.frontier.push_back(1);
	auto& record = state.records[42];
	record.desired = record.target = record.demand = 1;
	Require(state.EvaluateCandidate(42, record, State::Selection::Full).has_value(),
		"An ongoing rescan blocked a validated reduction");
	record.consumers.unverifiedConsumer = true;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::InventoryIncomplete,
		"An unverified new consumer admitted a reduction");
	record.consumers.unverifiedConsumer = false;
	record.stableSince = clockNow;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::DemandSettling,
		"Rescan progress bypassed the demand settling hold");
	record.stableSince = 0;
	record.rejectedSourceEpoch = state.epoch;
	const auto visits = record.visits;
	const auto savedClock = clockNow;
	clockNow += 60000;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && record.visits == visits && state.diagnostics.lastBlock == Block::SourceLayout,
		"An incompatible source repeated demand work or became eligible after a timed retry");
	auto& other = state.records[43];
	other.desired = other.target = other.demand = 1;
	Require(state.EvaluateCandidate(43, other, State::Selection::Full).has_value(),
		"An incompatible source blocked an unrelated texture");
	++state.epoch;
	Require(state.EvaluateCandidate(42, record, State::Selection::Full).has_value(),
		"A new lifecycle epoch could not revalidate a previously rejected source");
	clockNow = savedClock;
}

void CheckMovingPressureReductions()
{
	using State = TextureStreaming::State;
	const auto savedClock = clockNow;
	State state;
	state.pressure.conserving = true;
	state.memory.local.CurrentUsage = state.memory.local.Budget - 512 * Policy::MiB;
	auto& record = state.records[42];
	for (const auto drop : { 1u, 2u, 3u, 1u, 2u }) {
		clockNow += 100;
		record.target = record.demand = drop;
		const auto candidate = state.EvaluateCandidate(42, record, State::Selection::Full);
		Require(candidate && record.candidateDrop == drop && record.stableSince == clockNow,
			"Changing safe mip demand delayed reclamation under severe pressure");
	}
	record.consumers.unverifiedConsumer = true;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::InventoryIncomplete,
		"Pressure bypassed shared-consumer verification");
	record.consumers.unverifiedConsumer = false;
	Memory::fits = false;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::ReplacementHeadroom,
		"Pressure bypassed replacement peak admission");
	Memory::fits = true;
	record.admissionRetry = {};
	state.memory.fresh = false;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::DemandSettling,
		"Stale memory telemetry authorized accelerated reduction");
	state.memory.fresh = true;
	state.memory.local.CurrentUsage--;
	Require(!state.EvaluateCandidate(42, record, State::Selection::Full) && state.diagnostics.lastBlock == Block::DemandSettling,
		"Moderate pressure bypassed normal settling");
	clockNow += Policy::StableDemandMs;
	Require(state.EvaluateCandidate(42, record, State::Selection::Full).has_value(),
		"Normal settling failed after pressure eased");
	clockNow = savedClock;
}

int main()
{
	try {
		CheckPreparationAdmission();
		CheckMemoryRetryAndHold();
		CheckSourceIdentity();
		CheckPreparationOverlap();
		CheckRetainedPriorities();
		CheckExpandedAdmissions();
		CheckRescanAndRejectedSources();
		CheckMovingPressureReductions();
		using State = TextureStreaming::State;
		using Selection = State::Selection;
		const auto unlimited = State::Deadline::max();
		for (const bool restore : { false, true }) {
			State expensive;
			expensive.concurrentCreation = false;
			auto& record = expensive.records[42];
			record.drop = restore ? 2 : 0;
			record.desired = record.target = record.demand = restore ? 0 : 1;
			record.sourceValidated = true;
			if (restore)
				expensive.reducedRecords.insert(42);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
			expensive.demandCompletesAt = deadline;
			expensive.Select(deadline, restore ? Selection::Reduced : Selection::Full);
			Require(expensive.reading || expensive.transaction.has_value(), "An admitted candidate starved when demand exhausted its CPU slice");
		}
		State learning;
		learning.workSchedule.mode = StreamingTextures::InventoryWork::Learning;
		for (unsigned id = 1; id <= 160; ++id) learning.records.emplace(id, State::Record{});
		learning.learningRemaining = learning.records.size();
		learning.Select(State::Deadline::min(), Selection::Full);
		Require(learning.learningRemaining == 160, "Expired deadline consumed learning work");
		learning.Select(unlimited, Selection::Full);
		Require(learning.learningRemaining == 96, "Learning failed to bound a frame to 64 records");
		learning.reading = true;
		learning.Select(unlimited, Selection::Full);
		Require(learning.learningRemaining == 96, "Busy reader consumed learning work");
		learning.reading = false;
		learning.Select(unlimited, Selection::Full);
		learning.Select(unlimited, Selection::Full);
		learning.Select(unlimited, Selection::Full);
		Require(learning.learningRemaining == 0, "Learning never completed");
		for (const auto& [id, record] : learning.records) Require(record.visits == 1, "Learning skipped or repeatedly swept a record");
		State active;
		active.workSchedule.mode = StreamingTextures::InventoryWork::Active;
		for (unsigned id = 1; id <= 3; ++id) active.records.emplace(id, State::Record{});
		for (unsigned id : { 1u, 2u }) {
			active.reducedRecords.insert(id);
			active.records.at(id).drop = active.records.at(id).target = 1;
		}
		active.records.at(2).previewProtected = true;
		active.Select(unlimited, Selection::Preview);
		Require(active.records.at(1).visits == 0 && active.records.at(2).visits == 1 && active.records.at(3).visits == 0, "Preview service visited unprotected records");
		active.Select(unlimited, Selection::Reduced);
		Require(active.records.at(1).visits == 1 && active.records.at(2).visits == 2 && active.records.at(3).visits == 0, "Reduced service visited full inventory");
		active.Select(unlimited, Selection::Full);
		Require(active.records.at(1).visits == 1 && active.records.at(2).visits == 2 && active.records.at(3).visits == 1, "Full service revisited reduced textures");
		active.records.at(1).target = 0;
		active.records.at(2).target = active.records.at(2).desired = 2;
		active.records.at(3).target = active.records.at(3).desired = 1;
		active.Select(unlimited, Selection::Reduced);
		Require(active.reading && active.reader.request.serial == 1 && active.reader.request.kind == ReadKind::Restore, "Reduction beat a required restoration");
		active.Select(unlimited, Selection::Full);
		Require(active.reader.request.serial == 1 && active.records.at(3).visits == 1, "Full selection replaced a pending restoration");
		active.reading = false;
		active.records.at(3).sourceValidated = true;
		active.Select(unlimited, Selection::Full);
		Require(active.transaction && active.transaction->payload.request.serial == 3, "Full inventory failed to admit a validated reduction");
		active.transaction.reset();
		active.retirements[0].emplace().payload.request.serial = 1;
		active.records.at(2).target = 0;
		active.records.at(2).demand = 0;
		active.Select(unlimited, Selection::Reduced);
		Require(active.reading && active.reader.request.serial == 2,
			"Per-resource retirement exclusivity blocked unrelated required detail or selected a retiring serial");
		active.reading = false;
		active.retirements[1].emplace();
		const auto visits = active.records.at(2).visits;
		active.Select(unlimited, Selection::Reduced);
		Require(!active.reading && active.records.at(2).visits == visits && active.diagnostics.lastBlock == Block::RetirementPending,
			"Retirement saturation admitted a reader job or evaluated more candidates");
		std::cout << "PASS: production selection budgets, learning completion, disjoint lanes, preview protection and restoration priority\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
