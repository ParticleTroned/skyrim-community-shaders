#include "Features/TextureStreaming/Diagnostics.h"
#include "Features/TextureStreaming/GeometryDemand.h"
#include "Features/TextureStreaming/MaterialDemandCache.h"
#include "Features/TextureStreaming/RestorationQueue.h"
#include "Features/TextureStreaming/WorkSchedule.h"
#include "commonlib_d3d_bridge_fake.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Policy = TextureStreamingPolicy;
using Block = StreamingTextures::Diagnostics::Block;
using HRESULT = int;
constexpr HRESULT S_OK = 0, S_FALSE = 1, E_UNEXPECTED = -1;
bool SUCCEEDED(HRESULT result) { return result >= 0; }
bool FAILED(HRESULT result) { return result < 0; }
constexpr unsigned D3D11_QUERY_EVENT = 0, D3D11_ASYNC_GETDATA_DONOTFLUSH = 1;
struct D3D11_QUERY_DESC
{
	unsigned Query, MiscFlags;
};
constexpr std::size_t maximumReducedTextures = 512;
constexpr auto uploadBytesPerFrame = 4 * Policy::MiB;
#define CS_GPU_PASS(name) ((void)0)
std::uint64_t clockNow = 10000;
std::uint64_t GetTickCount64() { return clockNow; }

struct ResourcePointer
{
	void* value = nullptr;
	void* Get() const { return value; }
	void Reset() { value = nullptr; }
	explicit operator bool() const { return value != nullptr; }
	void** operator&() { return &value; }
};
struct Context
{
	HRESULT retirementResult = S_FALSE;
	unsigned fences = 0, polls = 0;
	void End(void*) { ++fences; }
	HRESULT GetData(void*, void*, unsigned, unsigned)
	{
		++polls;
		return retirementResult;
	}
};
struct Device
{
	HRESULT creationResult = S_OK;
	HRESULT CreateQuery(const D3D11_QUERY_DESC*, void** query)
	{
		*query = this;
		return creationResult;
	}
};
namespace globals
{
	struct State
	{
		unsigned frameCount = 10;
	} frameState;
	auto* state = &frameState;
	namespace d3d
	{
		Context immediateContext;
		Device testDevice;
		auto* context = &immediateContext;
		auto* device = &testDevice;
	}
}
namespace logger
{
	template <class... Args>
	void info(const char*, Args&&...)
	{}
}
namespace Util
{
	void SetResourceName(void*, const char*) {}
}
struct TextureDescription
{
	std::uint64_t bytes = 4096;
};
struct Memory
{
	struct Snapshot
	{
		struct
		{
			std::uint64_t Budget = 8192 * Policy::MiB, CurrentUsage = 1024 * Policy::MiB;
		} local;
		std::uint64_t pendingBytes = 0, recoveryDemandBytes = 0, generation = 1, sequence = 1;
		bool priorityWork = false, fresh = true;
		bool Fresh(std::uint64_t) const { return fresh; }
	} snapshot;
	bool allowReservation = true, lastRefill = false, lastRequired = false, lastUrgent = false;
	unsigned reservationCalls = 0;
	std::uint64_t lastBytes = 0, lastReserve = 0;
	static Memory& Get()
	{
		static Memory value;
		return value;
	}
	unsigned forcedSamples = 0;
	Snapshot Sample(Device*, unsigned = 0, bool force = false)
	{
		forcedSamples += force;
		return snapshot;
	}
	bool TryReserveStreaming(Device*, std::uint64_t bytes, bool refill, bool required, std::uint64_t reserve, bool urgent, Snapshot* observation)
	{
		++reservationCalls;
		lastBytes = bytes;
		lastRefill = refill;
		lastRequired = required;
		lastReserve = reserve;
		lastUrgent = urgent;
		*observation = snapshot;
		return allowReservation;
	}
};
enum class ReadKind
{
	Restore,
	ValidateSource
};
struct TestUpload
{
	ResourcePointer texture, view, copySource;
	unsigned advances = 0, lastFirstMip = UINT32_MAX;
	std::uint64_t transferAllowance = 0, transferredBytes = 0;
	HRESULT result = S_FALSE;
	bool submitted = false;
	HRESULT Poll(Context*)
	{
		++advances;
		return result;
	}
	HRESULT Begin(Device*, const TextureDescription&, int, unsigned)
	{
		texture.value = view.value = this;
		return globals::d3d::device->creationResult;
	}
	HRESULT BeginCopy(Device* device, const TextureDescription& full, int srv, unsigned drop, void*, unsigned)
	{
		return Begin(device, full, srv, drop);
	}
	HRESULT Advance(Context*, int, std::uint64_t bytes, unsigned firstMip = 0)
	{
		++advances;
		transferAllowance += submitted ? 0 : bytes;
		transferredBytes += submitted ? 0 : std::min<std::uint64_t>(bytes, 64);
		lastFirstMip = firstMip;
		return result;
	}
	HRESULT AdvanceCopy(Context*, std::uint64_t bytes)
	{
		++advances;
		transferAllowance += submitted ? 0 : bytes;
		transferredBytes += submitted ? 0 : std::min<std::uint64_t>(bytes, 64);
		return result;
	}
};
struct DevicePointer
{
	Device* value = nullptr;
	Device* Get() const { return value; }
	explicit operator bool() const { return value != nullptr; }
};
struct ReadResult
{
	struct Request
	{
		std::uint64_t serial = 42, epoch = 1;
		unsigned drop = 1;
		ReadKind kind = ReadKind::Restore;
		std::string path = "textures/test.dds";
		bool preparationReservation = false, queuedBehindUpload = false;
		DevicePointer device;
	} request;
	TestUpload preparedUpload;
	ResourcePointer preparedRetirement;
	std::shared_ptr<int> image = std::make_shared<int>();
	unsigned imageFirstMip = 0;
	std::string error;
	std::uint64_t headerHash = 0, fileBytes = 0, sourceBytesRead = 0;
	bool sourceRejected = false;
};
namespace StreamingTextures
{
	namespace LoadHooks
	{
		std::string forgottenPath;
		void Forget(const std::string& path) { forgottenPath = path; }
	}
	std::uint64_t LogicalBytes(const TextureDescription& full, unsigned drop) { return full.bytes >> (2 * drop); }
	struct Origin
	{
		std::uint64_t serial;
		bool protectedConsumer;
	};
	HRESULT WriteOrigin(void*, const Origin&) { return S_OK; }
}
struct Engine
{
	int resource, view;
	void* texture = &resource;
	void* resourceView = &view;
	bool UAV = false;
};
struct Source
{
	Engine* rendererTexture = nullptr;
};
struct TextureStreaming
{
	struct State
	{
		struct Record
		{
			Engine* engine = nullptr;
			std::shared_ptr<Source> source;
			void* current = nullptr;
			void* currentView = nullptr;
			unsigned drop = 0, demanded = 2, cappedDrop = 0, demandCalls = 0;
			bool sourceValidated = false, protectedConsumer = false, previewProtected = false;
			std::uint64_t headerHash = 0, fileBytes = 0, retryAfter = 0;
			std::uint64_t rejectedSourceEpoch = 0;
			std::string path = "textures/test.dds";
			Policy::AdmissionRetry admissionRetry;
			Policy::RestorationHold restorationHold;
			double restorationUrgency = 1;
			TextureDescription full;
			int view = 0;
		};
		using Upload = TestUpload;
		struct Transaction
		{
			ReadResult payload;
			Upload upload;
			bool reservation = false, published = false, replacementCommitted = false, terrainConsumer = false;
			bool retirementFailed = false, resourcesReady = false;
			std::uint32_t lastPolledFrame = UINT32_MAX;
			Context* context = nullptr;
			ResourcePointer oldTexture, oldView, retirement;
			std::uint64_t logicalReductionBytes = 0;
		};
		struct Reader
		{
			std::optional<ReadResult> result;
			std::optional<ReadResult> Poll() { return std::exchange(result, std::nullopt); }
		} reader;
		bool reading = false, enabled = true;
		std::uint64_t readingSerial = 0;
		StreamingTextures::RestorationQueue<maximumReducedTextures> restorations;
		std::uint64_t epoch = 1, cancelled = 0, admissionDeferrals = 0;
		std::uint64_t sourceBytesRead = 0, sourceHeaderReads = 0, sourcePayloadReads = 0;
		unsigned terrainRetiredReductions = 0;
		std::uint64_t terrainRetiredLogicalBytes = 0;
		unsigned failures = 0, publications = 0, targetLimit = UINT32_MAX, demandDelayMs = 0, demandDelayFrames = 0;
		bool expireWorkDuringDemand = false;
		std::string detail;
		std::map<std::uint64_t, Record> records;
		std::vector<int> frontier;
		std::optional<Transaction> transaction;
		std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingRetirements> retirements;
		std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingUploads> uploads;
		Memory::Snapshot memory;
		Policy::Pressure pressure;
		StreamingTextures::Diagnostics diagnostics;
		StreamingTextures::PressureEpisode pressureEpisode;
		StreamingTextures::DemandContext demand;
		StreamingTextures::MaterialDemandCache materialDemand;
		StreamingTextures::FrameWorkBudget workBudget;
		struct
		{
			unsigned reserveMiB = 1024;
			bool retryOnHeadroom = true, urgentRestores = true, adaptiveRestoreHold = true;
			std::size_t maximumReducedTextures = ::maximumReducedTextures;
		} options;
		unsigned Demand(Record& record)
		{
			++diagnostics.demandChecks;
			++record.demandCalls;
			const auto distanceDrop = demand.Fresh(globals::state->frameCount, GetTickCount64()) ? record.demanded : 0;
			const auto result = enabled && !record.protectedConsumer ? std::max(distanceDrop, record.cappedDrop) : 0;
			clockNow += std::exchange(demandDelayMs, 0u);
			globals::state->frameCount += std::exchange(demandDelayFrames, 0u);
			if (expireWorkDuringDemand)
				workBudget.deadline = StreamingTextures::FrameWorkBudget::Clock::time_point::min();
			return result;
		}
		unsigned Target(const Record&, unsigned demanded) const { return std::min(demanded, targetLimit); }
		void Defer(Block block, const Record&) { diagnostics.Defer(block); }
		void CancelTransaction();
		void CancelUploads();
		bool HasRetirements() const;
		bool RetirementBackpressure() const;
		bool IsRetiring(std::uint64_t serial) const;
		std::size_t PendingReductions() const;
		void QueueRetirement();
		HRESULT Retire(Transaction&);
		void ServiceRetirements();
		void Fail(std::string reason)
		{
			++failures;
			detail = std::move(reason);
		}
		void Publish(Record&, Transaction& work)
		{
			++publications;
			work.published = work.replacementCommitted = true;
			work.oldTexture = work.upload.texture;
			work.oldView = work.upload.view;
			work.upload.texture.Reset();
			work.upload.view.Reset();
			work.context->End(work.retirement.Get());
		}
		std::unordered_set<std::uint64_t> reducedRecords;
		void ServicePreparation();
		void ServiceUpload();
		void ServiceTransaction(bool servicePending = true);
	};
};
namespace StreamingTextures
{
	HRESULT CreateReplacement(Device* device, const TextureDescription& full, int view, unsigned drop, void* source,
		unsigned sourceDrop, TestUpload& upload, ResourcePointer& retirement)
	{
		const auto result = source ? upload.BeginCopy(device, full, view, drop, source, sourceDrop) : upload.Begin(device, full, view, drop);
		if (SUCCEEDED(result))
			retirement.value = device;
		return result;
	}
}
#include "streaming_transaction_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
TextureStreaming::State MakeState(Engine& engine, unsigned resident, unsigned target, unsigned demanded)
{
	Memory::Get() = {};
	globals::d3d::testDevice = {};
	globals::d3d::immediateContext = {};
	globals::d3d::context = &globals::d3d::immediateContext;
	globals::frameState = {};
	clockNow = 10000;
	TextureStreaming::State state;
	auto& record = state.records[42];
	record.engine = &engine;
	record.source = std::make_shared<Source>(&engine);
	record.current = engine.texture;
	record.currentView = engine.resourceView;
	record.drop = resident;
	record.demanded = demanded;
	state.demand.eyeCount = 1;
	state.demand.frame = globals::state->frameCount;
	state.demand.sampledAtMs = clockNow;
	state.transaction.emplace();
	state.transaction->payload.request.drop = target;
	state.transaction->payload.request.kind = target > resident ? ReadKind::ValidateSource : ReadKind::Restore;
	return state;
}
void CheckRestorationAdmission()
{
	Engine engine;
	for (unsigned mode = 0; mode < 4; ++mode) {
		auto state = MakeState(engine, 2, 0, 0);
		auto& record = state.records.at(42);
		record.restorationUrgency = mode == 0 ? 2 : 1;
		record.previewProtected = mode == 1;
		state.options.urgentRestores = mode != 3;
		if (mode == 3)
			record.restorationUrgency = 8;
		state.ServiceTransaction();
		Require(Memory::Get().lastUrgent == (mode < 2), "Upload admission lost the urgent restoration policy");
	}
	for (unsigned mode = 0; mode < 5; ++mode) {
		auto state = MakeState(engine, 0, mode == 3 ? 1 : 2, 2);
		auto& record = state.records.at(42);
		record.restorationHold.Published(2, 0, clockNow - 4000);
		state.options.adaptiveRestoreHold = mode != 1;
		state.pressure.conserving = mode == 2;
		record.cappedDrop = mode >= 3 ? 1 : 0;
		state.ServiceTransaction();
		if (mode == 0 || mode == 4)
			Require(!state.transaction && state.cancelled == 1 && !Memory::Get().reservationCalls &&
						state.diagnostics.lastBlock == Block::RestoredDetailHold,
				"Restoration hold admitted a prepared reduction");
		else
			Require(state.transaction && Memory::Get().reservationCalls == 1, "Hold did not release for an explicit override or pressure");
	}
	auto pending = MakeState(engine, 0, 2, 2);
	pending.records.at(42).restorationHold.Published(2, 0, clockNow - 4000);
	pending.pressure.conserving = true;
	pending.ServiceTransaction();
	Require(pending.transaction && pending.transaction->upload.advances == 1, "Pressure did not admit the hold-cancellation fixture");
	pending.pressure.conserving = false;
	pending.ServiceTransaction();
	Require(!pending.transaction && pending.retirements[0] && pending.retirements[0]->reservation &&
				pending.retirements[0]->oldTexture && globals::d3d::context->fences == 1,
		"A newly active hold discarded an in-flight reduction without retirement");
	auto denied = MakeState(engine, 2, 0, 0);
	Memory::Get().allowReservation = false;
	Memory::Get().snapshot.sequence = 99;
	Memory::Get().snapshot.pendingBytes = 1024 * Policy::MiB;
	denied.ServiceTransaction();
	Require(denied.records.at(42).admissionRetry.sequence == 99 && denied.records.at(42).admissionRetry.headroom == 6144 * Policy::MiB,
		"Upload deferral retained the earlier discovery observation");
}
void CheckAdmission()
{
	Engine engine;
	for (const auto& test : { std::array{ 0u, 1u, 2u, UINT32_MAX, 0u, 0u },
			 std::array{ 2u, 0u, 0u, UINT32_MAX, 1u, 1u },
			 std::array{ 2u, 1u, 2u, UINT32_MAX, 1u, 0u },
			 std::array{ 2u, 0u, 2u, 0u, 1u, 0u } }) {
		auto state = MakeState(engine, test[0], test[1], test[2]);
		state.targetLimit = test[3];
		state.ServiceTransaction();
		Require(state.transaction && state.transaction->upload.advances == 1 && !state.cancelled,
			"Valid transaction did not advance its bounded upload");
		Require(state.records.at(42).demandCalls == 1 && state.diagnostics.demandChecks == 1,
			"Admission and reservation did not share exactly one demand evaluation");
		const auto& memory = Memory::Get();
		Require(memory.reservationCalls == 1 && memory.lastRefill == bool(test[4]) && memory.lastRequired == bool(test[5]) &&
					memory.lastBytes == (4096u >> (2 * test[1])) && memory.lastReserve == 1024 * Policy::MiB,
			"Reused demand changed replacement size, reserve, or required-refill classification");
		state.ServiceTransaction();
		Require(state.records.at(42).demandCalls == 2 && state.transaction->upload.advances == 2 && memory.reservationCalls == 1,
			"An existing reservation skipped revalidation or reserved memory again");
	}
}
void CheckRevalidation()
{
	Engine engine;
	for (unsigned change = 0; change < 5; ++change) {
		auto state = MakeState(engine, 0, 1, 2);
		state.ServiceTransaction();
		auto& record = state.records.at(42);
		switch (change) {
		case 0:
			clockNow += StreamingTextures::DemandContext::MaximumAgeMs + 1;
			break;
		case 1:
			globals::state->frameCount += 2;
			break;
		case 2:
			record.protectedConsumer = true;
			break;
		case 3:
			record.demanded = 0;
			break;
		case 4:
			state.enabled = false;
			break;
		}
		state.ServiceTransaction();
		Require(!state.transaction && state.cancelled == 1 && record.demandCalls == 2 && Memory::Get().reservationCalls == 1,
			"Demand was retained across a later service call or failed to cancel an unsafe reduction");
	}
	for (const auto& age : { std::pair{ 1u, StreamingTextures::DemandContext::MaximumAgeMs }, std::pair{ 0u, std::uint64_t{ 0 } } }) {
		auto state = MakeState(engine, 0, 1, 2);
		globals::state->frameCount += age.first;
		clockNow += age.second;
		state.ServiceTransaction();
		Require(state.transaction && state.records.at(42).demandCalls == 1, "Valid freshness boundary rejected admission");
	}
	for (const bool frameExpiry : { false, true }) {
		auto expires = MakeState(engine, 0, 1, 2);
		expires.demandDelayMs = frameExpiry ? 0 : StreamingTextures::DemandContext::MaximumAgeMs + 1;
		expires.demandDelayFrames = frameExpiry ? 2 : 0;
		expires.ServiceTransaction();
		Require(!expires.transaction && expires.cancelled == 1 && expires.records.at(42).demandCalls == 2 &&
					!Memory::Get().reservationCalls,
			"Demand that expired during evaluation authorized a reduction");

		auto capped = MakeState(engine, 0, 1, 2);
		capped.records.at(42).cappedDrop = 1;
		capped.demandDelayMs = frameExpiry ? 0 : StreamingTextures::DemandContext::MaximumAgeMs + 1;
		capped.demandDelayFrames = frameExpiry ? 2 : 0;
		capped.ServiceTransaction();
		Require(capped.transaction && capped.records.at(42).demandCalls == 2 && Memory::Get().reservationCalls == 1,
			"Expired projection discarded an independently valid size cap");
		capped.ServiceTransaction();
		Require(capped.transaction && capped.records.at(42).demandCalls == 3 && Memory::Get().reservationCalls == 1,
			"An existing capped upload repeated admission or skipped live revalidation");
	}
	auto refill = MakeState(engine, 2, 1, 2);
	refill.demandDelayMs = StreamingTextures::DemandContext::MaximumAgeMs + 1;
	refill.ServiceTransaction();
	Require(!refill.transaction && !Memory::Get().reservationCalls,
		"Expired demand retained a partial refill that now requires full detail");
	auto fullRefill = MakeState(engine, 2, 0, 2);
	fullRefill.demandDelayMs = StreamingTextures::DemandContext::MaximumAgeMs + 1;
	fullRefill.ServiceTransaction();
	Require(fullRefill.transaction && fullRefill.records.at(42).demandCalls == 2 && Memory::Get().lastRequired,
		"Expired projection failed to classify the full-detail refill as required");
}
void CheckRejection()
{
	Engine engine;
	for (unsigned change = 0; change < 6; ++change) {
		auto state = MakeState(engine, 0, 1, 2);
		auto& record = state.records.at(42);
		switch (change) {
		case 0:
			record.source->rendererTexture = nullptr;
			break;
		case 1:
			record.current = nullptr;
			break;
		case 2:
			record.currentView = nullptr;
			break;
		case 3:
			engine.UAV = true;
			break;
		case 4:
			++state.transaction->payload.request.epoch;
			break;
		case 5:
			++state.transaction->payload.request.serial;
			break;
		}
		state.ServiceTransaction();
		Require(!state.transaction && state.cancelled == 1 && !record.demandCalls && !Memory::Get().reservationCalls,
			"Invalid source or request reached demand evaluation or memory admission");
		engine.UAV = false;
	}
	auto excessive = MakeState(engine, 0, 2, 1);
	excessive.ServiceTransaction();
	Require(!excessive.transaction && excessive.cancelled == 1 && excessive.records.at(42).demandCalls == 1 &&
				!Memory::Get().reservationCalls,
		"An excessive reduction reached reservation");
	auto denied = MakeState(engine, 0, 1, 2);
	Memory::Get().allowReservation = false;
	denied.ServiceTransaction();
	Require(!denied.transaction && denied.admissionDeferrals == 1 && denied.records.at(42).admissionRetry.afterMs == clockNow + 1000 && denied.records.at(42).retryAfter == 0 &&
				denied.diagnostics.lastBlock == Block::ReplacementHeadroom && denied.records.at(42).demandCalls == 1,
		"Reservation rejection lost its backoff, diagnostics, or single demand evaluation");
	auto failed = MakeState(engine, 0, 1, 2);
	globals::d3d::device->creationResult = E_UNEXPECTED;
	failed.ServiceTransaction();
	Require(!failed.transaction && failed.failures == 1 && failed.records.at(42).retryAfter == clockNow + 10000,
		"Creation failure did not release its transaction and retain retry behavior");
	auto priority = MakeState(engine, 2, 0, 0);
	Memory::Get().snapshot.priorityWork = true;
	priority.ServiceTransaction();
	Require(!priority.transaction && priority.cancelled == 1 && priority.diagnostics.lastBlock == Block::PriorityWork,
		"Priority work failed to cancel a refill after admission");
}
void CheckInventoryPublication()
{
	Engine engine;
	auto state = MakeState(engine, 0, 1, 2);
	state.frontier.push_back(1);
	state.transaction->upload.result = S_OK;
	state.ServiceTransaction();
	Require(!state.transaction && state.HasRetirements() && !state.cancelled && state.publications == 1,
		"An unrelated inventory refresh cancelled a validated, completed reduction");
}

void CheckDemandCancellation()
{
	Engine engine;
	auto state = MakeState(engine, 0, 1, 2);
	state.frontier.push_back(1);
	state.ServiceTransaction();
	state.records.at(42).demanded = 0;
	state.transaction->upload.result = S_OK;
	state.ServiceTransaction();
	Require(!state.transaction && state.HasRetirements() && state.cancelled == 1 && !state.publications,
		"Changed demand retained the active upload or published unsafe detail");
	auto& pending = state.retirements[0];
	Require(pending && pending->reservation && pending->oldTexture && pending->oldView &&
				pending->context == globals::d3d::context && globals::d3d::context->fences == 1,
		"Yielded work lost its resources, reservation or owning completion fence");
	Require(state.IsRetiring(42) && !state.IsRetiring(43) && !state.RetirementBackpressure(),
		"One retirement blocked unrelated work or lost per-resource exclusivity");
	state.ServiceRetirements();
	Require(pending && pending->oldTexture && !Memory::Get().forcedSamples,
		"Pending GPU work released resources or sampled post-release memory prematurely");
	globals::d3d::context->retirementResult = S_OK;
	Memory::Get().snapshot.fresh = false;
	state.ServiceRetirements();
	Require(pending && pending->reservation && !pending->oldTexture && !pending->oldView && Memory::Get().forcedSamples == 1,
		"Completed work released its reservation without a fresh post-release memory observation");
	Memory::Get().snapshot.fresh = true;
	state.ServiceRetirements();
	Require(!state.HasRetirements() && !state.IsRetiring(42) && state.diagnostics.retiredCancelledUploads == 1,
		"A completed cancellation did not release its bounded slot exactly once");
}

void CheckRetirementOverlap()
{
	Engine engine;
	auto state = MakeState(engine, 2, 0, 0);
	auto& pending = state.retirements[0].emplace();
	pending.payload.request.serial = 90;
	pending.context = globals::d3d::context;
	pending.published = pending.reservation = true;
	pending.retirement.value = &engine;
	pending.oldTexture.value = &engine;
	state.ServiceTransaction();
	Require(state.transaction && state.transaction->upload.advances == 1 && Memory::Get().lastRequired &&
				state.retirements[0] && state.retirements[0]->oldTexture,
		"Unrelated GPU retirement blocked a required restoration or released old resources");
	state.transaction->upload.result = S_OK;
	state.frontier.push_back(1);
	state.ServiceTransaction();
	Require(state.publications == 1 && !state.transaction && state.retirements[1] && !state.cancelled,
		"A required restore waited for inventory or failed to queue its retirement");
	Require(state.RetirementBackpressure(), "A full bounded retirement queue did not apply backpressure");
	state.transaction.emplace();
	state.transaction->published = true;
	state.transaction->payload.request.serial = 100;
	state.QueueRetirement();
	Require(state.transaction && state.transaction->payload.request.serial == 100 && state.retirements[0]->payload.request.serial == 90 &&
				state.retirements[1]->payload.request.serial == 42,
		"Queue saturation overwrote pending work or dropped its lossless fallback");
	state.transaction.reset();
	state.reading = true;
	state.reader.result.emplace();
	state.ServiceTransaction();
	Require(state.reading && state.reader.result && !state.transaction,
		"Retirement backpressure consumed a completed reader result without a free pipeline slot");
}

void CheckRetirementFailureAndContext()
{
	Engine engine;
	auto state = MakeState(engine, 2, 0, 0);
	state.transaction.reset();
	Context original, replacement;
	auto& pending = state.retirements[0].emplace();
	pending.context = &original;
	pending.published = pending.reservation = true;
	pending.retirement.value = pending.oldTexture.value = &engine;
	globals::d3d::context = &replacement;
	original.retirementResult = E_UNEXPECTED;
	state.enabled = false;
	++state.epoch;
	state.ServiceRetirements();
	Require(original.polls == 1 && replacement.polls == 0 && state.retirements[0] && pending.oldTexture && pending.reservation &&
				state.RetirementBackpressure() && state.diagnostics.lastBlock == Block::RetirementFailed,
		"Failed or old-device retirement lost ownership or admitted more work");
	original.retirementResult = S_OK;
	state.ServiceRetirements();
	Require(!state.HasRetirements() && !state.RetirementBackpressure() && original.polls == 2 && replacement.polls == 0,
		"Valid completion on the original context failed to recover retirement");
	globals::d3d::context = &globals::d3d::immediateContext;
}

void CheckPartialCancellation()
{
	Engine engine;
	auto state = MakeState(engine, 0, 1, 2);
	state.ServiceTransaction();
	Require(state.transaction && !state.transaction->upload.submitted && state.transaction->upload.advances == 1,
		"Partial-cancellation fixture did not enter an unfinished transfer");
	auto* original = globals::d3d::context;
	Context replacement;
	globals::d3d::context = &replacement;
	state.CancelTransaction();
	Require(!state.transaction && state.retirements[0] && state.retirements[0]->oldTexture && state.retirements[0]->reservation &&
				state.retirements[0]->context == original && original->fences == 1 && !replacement.fences,
		"An unfinished submission bypassed safe GPU retirement during cancellation");
	globals::d3d::context = original;
}

void CheckPreparedCancellation()
{
	Engine engine;
	for (unsigned change = 0; change < 8; ++change) {
		auto state = MakeState(engine, 0, 1, 2);
		auto& work = *state.transaction;
		work.reservation = true;
		work.upload.texture.value = work.upload.view.value = work.retirement.value = &engine;
		auto& record = state.records.at(42);
		switch (change) {
		case 0:
			++work.payload.request.epoch;
			break;
		case 1:
			++work.payload.request.serial;
			break;
		case 2:
			work.payload.request.device.value = reinterpret_cast<Device*>(&engine);
			break;
		case 3:
			record.source->rendererTexture = nullptr;
			break;
		case 4:
			record.current = nullptr;
			break;
		case 5:
			record.currentView = nullptr;
			break;
		case 6:
			engine.UAV = true;
			break;
		case 7:
			record.demanded = 0;
			break;
		}
		Require(!work.context && !work.resourcesReady && !work.upload.advances,
			"Prepared-cancellation fixture already bound an upload context");
		state.ServiceTransaction();
		Require(!state.transaction && !state.HasRetirements() && state.cancelled == 1 &&
					!globals::d3d::context->fences && !Memory::Get().reservationCalls,
			"Rejected preparation retained unissued GPU work or used an unbound context");
		engine.UAV = false;
	}
	auto state = MakeState(engine, 0, 1, 0);
	state.transaction.reset();
	state.reading = true;
	state.reader.result.emplace();
	auto& result = *state.reader.result;
	result.request.preparationReservation = true;
	result.request.device.value = globals::d3d::device;
	result.preparedUpload.texture.value = result.preparedUpload.view.value = result.preparedRetirement.value = &engine;
	state.ServiceTransaction();
	Require(!state.reading && !state.reader.result && !state.transaction && !state.HasRetirements() && state.cancelled == 1 &&
				!globals::d3d::context->fences && !Memory::Get().reservationCalls,
		"Demand rejection after worker handoff failed to release the prepared transaction");
}

void CheckPreparedDemandFreshness()
{
	Engine engine;
	for (const bool frameExpiry : { false, true }) {
		for (const bool capped : { false, true }) {
			auto state = MakeState(engine, 0, 1, 2);
			auto& work = *state.transaction;
			work.reservation = true;
			work.upload.texture.value = work.upload.view.value = work.retirement.value = &engine;
			state.records.at(42).cappedDrop = capped ? 1 : 0;
			state.demandDelayMs = frameExpiry ? 0 : StreamingTextures::DemandContext::MaximumAgeMs + 1;
			state.demandDelayFrames = frameExpiry ? 2 : 0;
			state.ServiceTransaction();
			Require(state.records.at(42).demandCalls == 2 && !Memory::Get().reservationCalls,
				"Prepared work bypassed freshness revalidation or repeated memory admission");
			Require(capped ? state.transaction && state.transaction->upload.advances == 1 :
							 !state.transaction && state.cancelled == 1 && !state.HasRetirements() && !globals::d3d::context->fences,
				"Prepared work used expired projected demand or discarded a valid size cap");
		}
	}
}

void CheckSourceFailures()
{
	Engine engine;
	for (const bool permanent : { false, true }) {
		auto state = MakeState(engine, 0, 1, 2);
		state.transaction.reset();
		state.reading = true;
		auto& result = state.reader.result.emplace();
		result.error = "Source failed";
		result.sourceRejected = permanent;
		auto& record = state.records.at(42);
		record.sourceValidated = true;
		StreamingTextures::LoadHooks::forgottenPath.clear();
		state.ServicePreparation();
		Require(!state.reading && !state.transaction && state.failures == 1,
			"A failed source retained a reader or admitted an upload");
		Require(permanent ? record.rejectedSourceEpoch == state.epoch && !record.sourceValidated && !record.retryAfter &&
								StreamingTextures::LoadHooks::forgottenPath == record.path :
							!record.rejectedSourceEpoch && record.retryAfter == clockNow + 10000 && StreamingTextures::LoadHooks::forgottenPath.empty(),
			"Source rejection and transient failure did not retain distinct retry policies");
	}
	{
		auto reduced = MakeState(engine, 2, 0, 0);
		reduced.transaction.reset();
		reduced.reading = true;
		auto& result = reduced.reader.result.emplace();
		result.error = "Restoration source changed";
		result.sourceRejected = true;
		reduced.ServicePreparation();
		const auto& record = reduced.records.at(42);
		Require(!record.rejectedSourceEpoch && record.retryAfter == clockNow + 10000 && !record.sourceValidated,
			"A source mismatch permanently disabled restoration of an already reduced texture");
	}
	auto state = MakeState(engine, 0, 1, 2);
	state.transaction.reset();
	state.reading = true;
	auto& stale = state.reader.result.emplace();
	stale.error = "Stale source failure";
	stale.sourceRejected = true;
	++stale.request.epoch;
	state.ServicePreparation();
	Require(!state.failures && !state.records.at(42).rejectedSourceEpoch,
		"A stale reader result rejected the current resource generation");
}

void CheckPreparedResults()
{
	Engine engine;
	auto state = MakeState(engine, 2, 1, 1);
	state.transaction.reset();
	state.reading = true;
	state.reader.result.emplace();
	auto& result = *state.reader.result;
	result.request.drop = 1;
	result.imageFirstMip = 1;
	result.request.preparationReservation = true;
	result.request.device.value = globals::d3d::device;
	result.preparedUpload.texture.value = &engine;
	result.preparedUpload.view.value = &engine;
	result.preparedRetirement.value = &engine;
	Memory::Get().allowReservation = false;
	globals::d3d::device->creationResult = -1;
	state.ServiceTransaction();
	Require(state.transaction && state.transaction->resourcesReady && state.transaction->upload.advances == 1 && state.transaction->upload.lastFirstMip == 1 &&
				!Memory::Get().reservationCalls && !state.failures,
		"Required preparation re-created resources, re-admitted memory or added a second worker polling cycle");
	state = MakeState(engine, 2, 0, 0);
	state.transaction->payload.request.device.value = reinterpret_cast<Device*>(&engine);
	state.ServiceTransaction();
	Require(!state.transaction && state.cancelled == 1 && !Memory::Get().reservationCalls,
		"Prepared work from a different device reached upload admission");
}

void PrepareAhead(TextureStreaming::State& state, Engine& engine)
{
	auto& record = state.records[43];
	record = state.records.at(42);
	record.engine = &engine;
	record.source = std::make_shared<Source>(&engine);
	record.current = engine.texture;
	record.currentView = engine.resourceView;
	record.drop = 2;
	record.demanded = 0;
	state.reading = true;
	state.readingSerial = 43;
	auto& result = state.reader.result.emplace();
	result.request.serial = 43;
	result.request.epoch = state.epoch;
	result.request.drop = 0;
	result.request.preparationReservation = true;
	result.request.device.value = globals::d3d::device;
	result.preparedUpload.texture.value = result.preparedUpload.view.value = result.preparedRetirement.value = &engine;
}

void CheckPreparationPipeline()
{
	Engine activeEngine, aheadEngine;
	auto state = MakeState(activeEngine, 2, 0, 0);
	state.ServiceTransaction();
	state.transaction->upload.submitted = true;
	PrepareAhead(state, aheadEngine);
	state.ServiceTransaction();
	Require(state.uploads[0] && state.uploads[0]->payload.request.serial == 42 && state.transaction &&
				state.transaction->payload.request.serial == 43 && !state.reading && !state.reader.result && !state.publications,
		"A submitted copy blocked independent prepared work or published before completion");
	Require(state.workBudget.remainingBytes == uploadBytesPerFrame - 128,
		"Overlapped jobs did not share their actual transfer-byte allowance");
	const auto advances = state.uploads[0]->upload.advances;
	state.ServiceTransaction();
	Require(state.uploads[0]->upload.advances == advances, "A queued fence was repeatedly polled in one native frame");
	state.uploads[0]->upload.result = S_OK;
	++globals::state->frameCount;
	state.workBudget.Begin();
	const auto reservations = Memory::Get().reservationCalls;
	state.ServiceTransaction();
	Require(state.publications == 1 && !state.uploads[0] && state.transaction && state.retirements[0] &&
				state.retirements[0]->oldTexture && Memory::Get().reservationCalls == reservations,
		"Queued publication repeated admission, lost its active owner or released unretired resources");

	state = MakeState(activeEngine, 0, 1, 2);
	state.ServiceTransaction();
	state.transaction->upload.submitted = true;
	state.ServiceTransaction();
	Require(state.uploads[0] && state.PendingReductions() == 1 && state.IsRetiring(42),
		"An unpublished reduction disappeared from admission or identity tracking");
	++state.epoch;
	state.CancelUploads();
	Require(!state.uploads[0] && state.retirements[0] && state.retirements[0]->reservation &&
				state.retirements[0]->oldTexture && !state.publications,
		"Cancellation released submitted resources or published obsolete detail");

	state = MakeState(activeEngine, 0, 1, 2);
	state.ServiceTransaction();
	state.transaction->upload.submitted = true;
	state.ServiceTransaction();
	for (auto& slot : state.retirements) {
		auto& retired = slot.emplace();
		retired.published = retired.reservation = true;
		retired.context = globals::d3d::context;
		retired.retirement.value = retired.oldTexture.value = &aheadEngine;
	}
	state.CancelUploads();
	Require(state.uploads[0] && state.uploads[0]->published && state.uploads[0]->oldTexture && state.uploads[0]->reservation &&
				state.RetirementBackpressure() && !state.publications,
		"Cancellation at full retirement capacity lost its owning upload slot");
	globals::d3d::context->retirementResult = S_OK;
	++globals::state->frameCount;
	state.ServiceTransaction();
	Require(!state.HasRetirements() && !state.transaction && !state.publications,
		"Cancelled queued work failed to drain after valid GPU retirement");

	state = MakeState(activeEngine, 0, 1, 2);
	state.options.maximumReducedTextures = 128;
	for (unsigned id = 0; id < state.options.maximumReducedTextures; ++id)
		state.reducedRecords.insert(id + 100);
	state.ServiceTransaction();
	Require(!state.transaction && state.cancelled == 1 && !Memory::Get().reservationCalls &&
				state.diagnostics.lastBlock == Block::ReducedLimit,
		"Changed reduced capacity was not revalidated before the first transfer");

	state = MakeState(activeEngine, 2, 0, 0);
	state.workBudget.remainingBytes = 32;
	PrepareAhead(state, aheadEngine);
	state.ServiceTransaction();
	Require(state.transaction && state.transaction->upload.transferredBytes == 32 && !state.workBudget.remainingBytes && state.reading,
		"A partial allowance was exceeded or spent again on another job");
}

void CheckLookaheadPriority()
{
	Engine engine;
	for (const unsigned target : { 0u, 1u }) {
		for (const unsigned priority : { 1u, 2u, 3u }) {
			auto state = MakeState(engine, 2, target, 2);
			state.transaction->payload.request.queuedBehindUpload = true;
			state.restorations.Observe({ priority, 1, 1, 0, 99 }, clockNow);
			state.ServiceTransaction();
			Require((state.cancelled == 1) == (priority > 1) &&
						(state.transaction.has_value() == (priority == 1)),
				"Prepared optional work ignored a newly known required restore or churned at equal priority");
			if (priority > 1)
				Require(!Memory::Get().reservationCalls && !globals::d3d::context->fences,
					"Yielded private preparation issued graphics work or repeated admission");
		}
	}
	auto reduction = MakeState(engine, 0, 1, 2);
	reduction.transaction->payload.request.queuedBehindUpload = true;
	reduction.restorations.Observe({ 1, 1, 1, 0, 99 }, clockNow);
	reduction.ServiceTransaction();
	Require(!reduction.transaction && reduction.cancelled == 1 && !Memory::Get().reservationCalls,
		"A prepared reduction bypassed a known restoration");
	auto state = MakeState(engine, 2, 0, 0);
	state.transaction->payload.request.queuedBehindUpload = true;
	state.restorations.Observe({ 2, 64, 1, 0, 99 }, clockNow);
	state.ServiceTransaction();
	Require(state.transaction && !state.cancelled, "Required look-ahead work churned behind another required restore");
	state.restorations.Observe({ 3, 1, 1, 0, 100 }, clockNow);
	state.ServiceTransaction();
	Require(state.transaction && !state.cancelled, "A priority change discarded an already started transfer");
	state = MakeState(engine, 2, 0, 0);
	state.transaction->payload.request.queuedBehindUpload = true;
	state.restorations.Observe({ 3, 1, 1, 0, 99 }, clockNow);
	state.ServiceTransaction();
	Require(!state.transaction && state.cancelled == 1, "A private required preparation bypassed a known preview restore");
	state = MakeState(engine, 2, 0, 0);
	state.records.at(42).previewProtected = true;
	state.transaction->payload.request.queuedBehindUpload = true;
	state.restorations.Observe({ 3, 64, 1, 0, 99 }, clockNow);
	state.ServiceTransaction();
	Require(state.transaction && !state.cancelled, "An equal-priority preview preparation churned at handoff");
}

void CheckQueuedCompletionWork()
{
	Engine engine;
	for (const bool failure : { false, true }) {
		auto state = MakeState(engine, 0, 1, 2);
		state.ServiceTransaction();
		state.transaction->upload.submitted = true;
		const auto demandCalls = state.records.at(42).demandCalls;
		state.ServiceTransaction();
		Require(state.uploads[0] && state.records.at(42).demandCalls == demandCalls,
			"An incomplete upload recomputed material demand");
		++globals::state->frameCount;
		const auto polls = state.uploads[0]->upload.advances;
		state.ServiceTransaction(false);
		Require(state.uploads[0]->upload.advances == polls, "A same-frame handoff repeated pending GPU work");
		state.ServiceTransaction();
		Require(state.uploads[0]->upload.advances == polls + 1 && state.records.at(42).demandCalls == demandCalls,
			"An unfinished queued upload skipped its fence or repeated demand");
		state.records.at(42).demanded = 0;
		state.uploads[0]->upload.result = failure ? E_UNEXPECTED : S_OK;
		++globals::state->frameCount;
		state.ServiceTransaction();
		Require(!state.uploads[0] && !state.publications && state.retirements[0] && state.retirements[0]->reservation &&
					state.retirements[0]->oldTexture && state.records.at(42).demandCalls == demandCalls + !failure,
			"Queued completion failed to revalidate demand or lost failed/cancelled GPU ownership");
		Require(state.failures == static_cast<unsigned>(failure), "Queued fence failure lost its error report");
		const auto retirementPolls = globals::d3d::context->polls;
		state.ServiceTransaction(false);
		Require(globals::d3d::context->polls == retirementPolls, "A transfer handoff repeated retirement polling");
	}
}

void CheckBudgetProgress()
{
	Engine engine;
	auto state = MakeState(engine, 2, 0, 0);
	state.expireWorkDuringDemand = true;
	state.ServiceTransaction();
	Require(state.transaction && state.transaction->upload.advances == 1 && !state.workBudget.Available(),
		"An admitted demand check consumed its slice without advancing the upload");
	state.ServiceTransaction();
	Require(state.transaction->upload.advances == 1, "An expired budget admitted another transfer");
	state.expireWorkDuringDemand = false;
	state.workBudget.deadline = StreamingTextures::FrameWorkBudget::Clock::time_point::max();
	state.transaction->upload.submitted = true;
	state.transaction->upload.result = S_OK;
	state.expireWorkDuringDemand = true;
	state.ServiceTransaction();
	Require(state.publications == 1 && state.retirements[0], "A completed upload starved when publication validation exhausted the slice");
}

int main()
{
	try {
		CheckAdmission();
		CheckRestorationAdmission();
		CheckRevalidation();
		CheckRejection();
		CheckInventoryPublication();
		CheckSourceFailures();
		CheckDemandCancellation();
		CheckRetirementOverlap();
		CheckRetirementFailureAndContext();
		CheckPartialCancellation();
		CheckPreparedCancellation();
		CheckPreparedDemandFreshness();
		CheckPreparedResults();
		CheckPreparationPipeline();
		CheckLookaheadPriority();
		CheckQueuedCompletionWork();
		CheckBudgetProgress();
		std::cout << "PASS: transaction demand reuse, required/optional admission, freshness, revalidation and failure paths\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
