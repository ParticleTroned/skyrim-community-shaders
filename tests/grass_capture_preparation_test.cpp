#include "Features/GrassOptimizations/GrassCapturePreparation.h"
#include <chrono>
#include <iostream>
#include <set>
#include <stdexcept>

namespace
{
	using namespace GrassCapturePreparation;
	using QueueType = Queue<uint32_t, 16>;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Gate
	{
		std::mutex mutex;
		std::condition_variable_any changed;
		std::set<uint32_t> allowed;
		std::vector<uint32_t> entered;
		bool throwing = false;
		void WaitFor(size_t count)
		{
			std::unique_lock lock(mutex);
			Require(changed.wait_for(lock, std::chrono::seconds(3), [&] { return entered.size() >= count; }), "Worker did not reach the expected gate");
		}
		void Release(uint32_t value)
		{
			std::scoped_lock lock(mutex);
			allowed.insert(value);
			changed.notify_all();
		}
	};
	Gate* gate = nullptr;
	uint32_t Prepare(std::span<const uint8_t> bytes, std::stop_token stop)
	{
		std::unique_lock lock(gate->mutex);
		const uint32_t value = bytes.front();
		gate->entered.push_back(value);
		gate->changed.notify_all();
		gate->changed.wait(lock, stop, [&] { return gate->allowed.contains(value); });
		if (gate->throwing)
			throw std::runtime_error("Preparation failure");
		return value;
	}
	Key MakeKey(uint32_t id, uint32_t count = 1)
	{
		return { id, id, id, id, 0, id, count };
	}
	bool Submit(QueueType& queue, uint32_t id, std::function<bool()> current = [] { return true; }, size_t size = GrassPolicy::kRecordBytes, uint32_t frame = 0)
	{
		std::vector<uint8_t> input(size, uint8_t(id));
		const auto accepted = queue.Submit(MakeKey(id, uint32_t(size / GrassPolicy::kRecordBytes)), input, frame, std::move(current));
		std::ranges::fill(input, uint8_t{ 0 });
		return accepted;
	}
	void CheckPriorityAndOwnership()
	{
		Gate control;
		gate = &control;
		QueueType queue(Prepare);
		Require(Submit(queue, 1), "Initial snapshot rejected");
		control.WaitFor(1);
		Require(Submit(queue, 2) && Submit(queue, 3), "Queued snapshots rejected");
		Require(Submit(queue, 2), "Repeated notification must coalesce");
		Require(queue.Find(MakeKey(3)).status == Status::Pending, "Demand waited for unfinished preparation");
		control.Release(1);
		control.WaitFor(2);
		Require(control.entered[1] == 3, "Visible demand did not precede queued offscreen work");
		const auto ready = queue.Find(MakeKey(1));
		Require(ready.status == Status::Ready && *ready.result == 1 && ready.bytes->front() == 1,
			"Worker borrowed modified caller data or failed to publish");
		control.Release(3);
		control.WaitFor(3);
		Require(control.entered[2] == 2, "Duplicate notification queued duplicate work");
		Require(queue.Find(MakeKey(3)).status == Status::Ready, "Completed visible work was lost");
		queue.Forget(1);
		Require(queue.Find(MakeKey(1)).status == Status::Missing && *ready.result == 1,
			"Retirement invalidated a consumer's owned result");
		// Destruction cancels the last gated task and joins it without a manual release.
	}
	void CheckNativeUploadIdentity()
	{
		auto captured = MakeKey(1);
		captured.gpuBuffer = 0;
		auto uploaded = captured;
		uploaded.cpuData = 0;
		uploaded.gpuBuffer = 42;
		Require(captured.Matches(uploaded), "Native upload invalidated an otherwise unchanged owned snapshot");
		for (unsigned change = 0; change < 5; ++change) {
			auto replaced = uploaded;
			if (change == 0)
				++replaced.lifetime;
			if (change == 1)
				++replaced.generation;
			if (change == 2)
				++replaced.group;
			if (change == 3)
				++replaced.index;
			if (change == 4)
				++replaced.count;
			Require(!captured.Matches(replaced), "Changed native identity reused an old capture");
		}
		uploaded.gpuBuffer = 0;
		Require(!captured.Matches(uploaded), "Capture without live native storage was reused");
	}
	void CheckInvalidationAndFailure()
	{
		Gate control;
		gate = &control;
		QueueType queue(Prepare);
		std::atomic_bool current{ true };
		Require(Submit(queue, 1, [&] { return current.load(); }), "Snapshot rejected");
		control.WaitFor(1);
		Require(Submit(queue, 2), "Successor rejected");
		current = false;
		queue.Prune(1);
		control.WaitFor(2);
		Require(queue.Find(MakeKey(1)).status == Status::Missing, "Invalidated running snapshot published");
		{
			std::scoped_lock lock(control.mutex);
			control.throwing = true;
		}
		control.Release(2);
		// Joining supplies a deterministic boundary for the separate failure test below.
	}
	uint32_t Fail(std::span<const uint8_t>, std::stop_token)
	{
		throw std::runtime_error("Expected worker failure");
	}
	void CheckFailureFallback()
	{
		QueueType queue(Fail);
		Require(Submit(queue, 1), "Failure fixture rejected before execution");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		std::exception_ptr failure;
		while (!(failure = queue.TakeFailure()) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::yield();
		Require(bool(failure), "Worker exception disappeared");
		Require(!queue.TakeFailure(), "Failure was reported repeatedly");
		Require(queue.Find(MakeKey(1)).status == Status::Missing && !Submit(queue, 2), "Failed preparation did not retain fallback");
	}
	void CheckCapacityAndExpiry()
	{
		Gate control;
		gate = &control;
		QueueType queue(Prepare);
		Require(!Submit(queue, 1, [] { return true; }, kSnapshotBytesPerFrame + GrassPolicy::kRecordBytes), "Oversized copy admitted");
		Require(!Submit(queue, 1, [] { return false; }), "Stale snapshot admitted");
		Require(Submit(queue, 1, [] { return true; }, kSnapshotBytesPerFrame, UINT32_MAX - 10), "Bounded copy rejected");
		control.WaitFor(1);
		const uint32_t count = kSnapshotBytesPerFrame / GrassPolicy::kRecordBytes;
		queue.Prune(UINT32_MAX - 11);
		Require(queue.Find(MakeKey(1, count)).status == Status::Pending, "Delayed caller expired a newer snapshot");
		const uint64_t charge = uint64_t(count) * (GrassPolicy::kRecordBytes + 16);
		const uint32_t capacity = uint32_t(kMaxBytes / charge);
		for (uint32_t id = 2; id <= capacity; ++id)
			Require(Submit(queue, id, [] { return true; }, kSnapshotBytesPerFrame, UINT32_MAX - 10), "Payload budget rejected early");
		Require(!Submit(queue, capacity + 1, [] { return true; }, kSnapshotBytesPerFrame, UINT32_MAX - 10), "Payload budget exceeded");
		queue.Prune(kExpireFrames - 12);
		Require(queue.Find(MakeKey(1, count)).status == Status::Pending, "Frame wrap expired fresh work");
		queue.Prune(kExpireFrames - 11);
		Require(queue.Find(MakeKey(1, count)).status == Status::Missing, "Expired work was still consumable");
		queue.Clear();
	}
	void CheckEntryCapacity()
	{
		Gate control;
		gate = &control;
		QueueType queue(Prepare);
		Require(Submit(queue, 1), "Initial snapshot rejected");
		control.WaitFor(1);
		for (uint32_t id = 2; id <= kMaxEntries; ++id)
			Require(Submit(queue, id), "Entry budget rejected early");
		Require(!Submit(queue, uint32_t(kMaxEntries + 1)), "Entry budget exceeded");
		queue.Clear();
		Require(queue.Find(MakeKey(1)).status == Status::Missing, "Cancelled running input remained consumable");
	}
}

int main()
{
	try {
		CheckPriorityAndOwnership();
		CheckNativeUploadIdentity();
		CheckInvalidationAndFailure();
		CheckFailureFallback();
		CheckCapacityAndExpiry();
		CheckEntryCapacity();
		std::cout << "Grass capture preparation ownership, priority, bounds, cancellation and failure checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
