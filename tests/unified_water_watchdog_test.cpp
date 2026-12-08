#ifdef NDEBUG
#	undef NDEBUG
#endif
#include <Windows.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

namespace logger
{
	std::mutex mutex;
	std::condition_variable changed;
	unsigned warnings = 0, errors = 0;
	std::atomic<bool> failWarnings{ false };
	template <class... Args>
	void info(Args&&...)
	{}
	template <class... Args>
	void warn(Args&&...)
	{
		if (failWarnings.load())
			throw std::runtime_error("injected logging failure");
		std::scoped_lock lock(mutex);
		++warnings;
		changed.notify_all();
	}
	template <class... Args>
	void error(Args&&...)
	{
		std::scoped_lock lock(mutex);
		++errors;
		changed.notify_all();
	}
}

// Exercise the real registry, worker and handoff ownership with controlled deadlines.
#include "Features/UnifiedWater/LoadWatchdog.cpp"

void Expire(uint64_t id)
{
	auto& state = WatchdogRegistry();
	std::scoped_lock lock(state.mutex);
	auto& entry = state.entries.at(id);
	entry.start = Clock::now() - std::chrono::seconds(11);
	entry.nextWarning = entry.start + WarningInterval;
	state.changed = true;
	state.wake.notify_all();
}

int main()
{
	const auto schema = WaterLoadWatchdog::Schema();
	assert(schema.at("properties").at("operations").at("maxItems") == MaximumOperations);
	assert(schema.at("properties").at("operations").at("items").at("required").size() == 5);
	{
		Registry idle;
		idle.worker = std::jthread([&idle](std::stop_token stop) { idle.Watch(stop); });
	}
	assert(!WaterLoadWatchdog::GetStatus().at("active").get<bool>());
	assert(!WatchdogRegistry().worker.joinable());
	std::optional<WaterLoadWatchdog> queued;
	uint64_t id = 0;
	{
		WaterLoadWatchdog root("building caches", "background operation");
		id = WaterLoadWatchdog::GetStatus().at("operations").at(0).at("id");
		queued.emplace(root);
		root.SetStep("queued publication", "waiting for the main thread");
	}
	assert(WaterLoadWatchdog::GetStatus().at("operations").size() == 1);
	assert(WaterLoadWatchdog::GetStatus().at("operations").at(0).at("stage") == "queued publication");
	{
		std::vector<std::jthread> jobs;
		for (unsigned i = 0; i < 8; ++i)
			jobs.emplace_back([] {
				WaterLoadWatchdog task("building worldspace", "parallel child");
				for (unsigned j = 0; j < 20; ++j)
					task.SetStep("writing worldspace", "parallel child");
			});
	}
	assert(WaterLoadWatchdog::GetStatus().at("operations").size() == 1);
	Expire(id);
	{
		std::unique_lock lock(logger::mutex);
		assert(logger::changed.wait_for(lock, std::chrono::seconds(3), [] { return logger::warnings > 0; }));
		assert(logger::warnings == 1);
	}
	queued->SetStep("publishing", "validating files");
	assert(!WaterLoadWatchdog::GetStatus().at("operations").at(0).at("prolonged").get<bool>());
	queued.reset();
	assert(!WaterLoadWatchdog::GetStatus().at("active").get<bool>());
	{
		std::vector<WaterLoadWatchdog> scopes;
		for (size_t i = 0; i < MaximumOperations + 1; ++i)
			scopes.emplace_back("capacity", "bounded admission");
		assert(WaterLoadWatchdog::GetStatus().at("operations").size() == MaximumOperations);
		assert(WaterLoadWatchdog::GetStatus().at("rejectedOperations") == 1);
	}
	{
		WaterLoadWatchdog scope("failing warning", "diagnostics must not terminate loading");
		id = WaterLoadWatchdog::GetStatus().at("operations").at(0).at("id");
		logger::failWarnings = true;
		Expire(id);
		std::unique_lock lock(logger::mutex);
		assert(logger::changed.wait_for(lock, std::chrono::seconds(3), [] { return logger::errors > 0; }));
		assert(WaterLoadWatchdog::GetStatus().at("watcherFailed").get<bool>());
	}
	assert(!WaterLoadWatchdog::GetStatus().at("active").get<bool>());
}
