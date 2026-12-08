#include "LoadWatchdog.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <Windows.h>
#	include <algorithm>
#	include <atomic>
#	include <chrono>
#	include <condition_variable>
#	include <cstdint>
#	include <cstddef>
#	include <utility>
#	include <limits>
#	include <mutex>
#	include <string>
#	include <thread>
#	include <unordered_map>
#	include <vector>
#	include <nlohmann/json.hpp>

namespace
{
	using Clock = std::chrono::steady_clock;
	constexpr auto WarningInterval = std::chrono::seconds(10);
	constexpr size_t MaximumOperations = 256;
	constexpr size_t MaximumLabelBytes = 256;

	struct Entry
	{
		std::string stage, detail;
		Clock::time_point start = Clock::now();
		Clock::time_point nextWarning = start + WarningInterval;
	};

	struct Registry
	{
		std::mutex mutex;
		std::condition_variable_any wake;
		std::unordered_map<uint64_t, Entry> entries;
		uint64_t nextID = 0;
		uint64_t rejected = 0;
		bool changed = false;
		std::atomic<bool> failed{ false };
		std::atomic<bool> failureReported{ false };
		std::jthread worker;

		~Registry()
		{
			worker.request_stop();
			wake.notify_all();
			// The worker is destroyed first and joins before its inputs are released.
		}

		void Fail() noexcept
		{
			failed.store(true);
			try {
				{
					std::scoped_lock lock(mutex);
					worker.request_stop();
					wake.notify_all();
				}
				if (failureReported.exchange(true))
					return;
				logger::error("[Unified Water] Load watchdog failed; water loading continues without automatic stall warnings");
			} catch (...) {
				OutputDebugStringA("[Unified Water] Load watchdog and diagnostic logging failed\n");
			}
		}

		void Watch(std::stop_token stop) noexcept
		{
			try {
				std::unique_lock lock(mutex);
				while (!stop.stop_requested()) {
					auto deadline = Clock::time_point::max();
					std::vector<std::pair<uint64_t, Entry>> warnings;
					const auto now = Clock::now();
					for (auto& [id, entry] : entries) {
						if (now >= entry.nextWarning) {
							warnings.emplace_back(id, entry);
							entry.nextWarning = now + WarningInterval;
						}
						deadline = std::min(deadline, entry.nextWarning);
					}
					changed = false;
					lock.unlock();
					for (const auto& [id, entry] : warnings) {
						logger::warn("[Unified Water] Operation {} observed in '{}' for {} s. Context: {}. This does not establish that the game thread is blocked.",
							id, entry.stage, std::chrono::duration_cast<std::chrono::seconds>(now - entry.start).count(), entry.detail);
					}
					lock.lock();
					if (deadline == Clock::time_point::max())
						wake.wait(lock, stop, [this] { return changed; });
					else
						wake.wait_until(lock, stop, deadline, [this] { return changed; });
				}
			} catch (...) {
				Fail();
			}
		}
	};

	Registry& WatchdogRegistry()
	{
		static Registry state;
		return state;
	}

	Entry MakeEntry(std::string_view stage, std::string_view detail)
	{
		return { std::string(stage.substr(0, MaximumLabelBytes)), std::string(detail.substr(0, MaximumLabelBytes)) };
	}
}

struct WaterLoadWatchdog::Lease
{
	uint64_t id = 0;
	~Lease()
	{
		if (!id)
			return;
		auto& state = WatchdogRegistry();
		std::scoped_lock lock(state.mutex);
		state.entries.erase(id);
		state.changed = true;
		state.wake.notify_all();
	}
};

WaterLoadWatchdog::WaterLoadWatchdog(std::string_view stage, std::string_view detail) noexcept
{
	Registry* registry = nullptr;
	try {
		registry = &WatchdogRegistry();
		auto& state = *registry;
		auto entry = MakeEntry(stage, detail);
		auto token = std::make_shared<Lease>();
		{
			std::scoped_lock lock(state.mutex);
			if (state.entries.size() == MaximumOperations || state.nextID == std::numeric_limits<uint64_t>::max()) {
				if (state.rejected != std::numeric_limits<uint64_t>::max())
					++state.rejected;
				return;
			}
			if (!state.worker.joinable() && !state.failed.load())
				state.worker = std::jthread([&state](std::stop_token stop) { state.Watch(stop); });
			const auto id = ++state.nextID;
			state.entries.emplace(id, std::move(entry));
			token->id = id;
			lease = std::move(token);
			state.changed = true;
			state.wake.notify_all();
		}
		logger::info("[Unified Water] Operation {}: {} ({})", lease->id, stage.substr(0, MaximumLabelBytes), detail.substr(0, MaximumLabelBytes));
	} catch (...) {
		if (registry)
			registry->Fail();
		else
			OutputDebugStringA("[Unified Water] Load watchdog initialization failed\n");
	}
}

void WaterLoadWatchdog::SetStep(std::string_view stage, std::string_view detail) const noexcept
{
	if (!lease)
		return;
	auto& state = WatchdogRegistry();
	try {
		auto entry = MakeEntry(stage, detail);
		{
			std::scoped_lock lock(state.mutex);
			const auto found = state.entries.find(lease->id);
			if (found == state.entries.end())
				return;
			found->second = std::move(entry);
			state.changed = true;
			state.wake.notify_all();
		}
		logger::info("[Unified Water] Operation {}: {} ({})", lease->id, stage.substr(0, MaximumLabelBytes), detail.substr(0, MaximumLabelBytes));
	} catch (...) {
		state.Fail();
	}
}

nlohmann::json WaterLoadWatchdog::GetStatus()
{
	auto& state = WatchdogRegistry();
	std::scoped_lock lock(state.mutex);
	auto operations = nlohmann::json::array();
	const auto now = Clock::now();
	for (const auto& [id, entry] : state.entries) {
		operations.push_back({ { "id", id }, { "stage", entry.stage }, { "detail", entry.detail },
			{ "elapsedMs", std::chrono::duration_cast<std::chrono::milliseconds>(now - entry.start).count() },
			{ "prolonged", now - entry.start >= WarningInterval } });
	}
	return { { "active", !state.entries.empty() }, { "watcherFailed", state.failed.load() },
		{ "rejectedOperations", state.rejected }, { "maximumOperations", MaximumOperations },
		{ "warningIntervalMs", 10000 }, { "operations", std::move(operations) } };
}

nlohmann::json WaterLoadWatchdog::Schema()
{
	const nlohmann::json operation = {
		{ "type", "object" },
		{ "required", { "id", "stage", "detail", "elapsedMs", "prolonged" } },
		{ "properties", { { "id", { { "type", "integer" }, { "minimum", 1 } } },
							{ "stage", { { "type", "string" } } },
							{ "detail", { { "type", "string" } } },
							{ "elapsedMs", { { "type", "integer" }, { "minimum", 0 } } },
							{ "prolonged", { { "type", "boolean" } } } } }
	};
	return {
		{ "type", "object" },
		{ "required", { "active", "watcherFailed", "rejectedOperations", "maximumOperations", "warningIntervalMs", "operations" } },
		{ "properties", { { "active", { { "type", "boolean" } } },
							{ "watcherFailed", { { "type", "boolean" } } },
							{ "rejectedOperations", { { "type", "integer" }, { "minimum", 0 } } },
							{ "maximumOperations", { { "const", MaximumOperations } } },
							{ "warningIntervalMs", { { "const", 10000 } } },
							{ "operations", { { "type", "array" }, { "maxItems", MaximumOperations }, { "items", operation } } } } }
	};
}
#endif
