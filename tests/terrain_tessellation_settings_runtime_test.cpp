#include "Features/TerrainTessellationSettings.h"

#include <atomic>
#include <barrier>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>

using json = nlohmann::json;

struct TerrainTessellation
{
	using Settings = TerrainTessellationPolicy::Settings;
	Settings GetSettings() const;
	void SetSettings(const Settings& settings);
	void ApplySettingsPatch(const json& patch);
	void SetPerformanceCostMeasurementEnabled(bool enabled);

	mutable std::mutex settingsMutex;
	Settings requested;
	std::atomic_bool requestedEnabled{ false };
};

#include "terrain_tessellation_settings_runtime_under_test.h"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

int main()
{
	try {
		TerrainTessellation feature;
		constexpr int Iterations = 2048;
		std::barrier phase(3);
		std::jthread rangeWriter([&] {
			for (int iteration = 0; iteration < Iterations; ++iteration) {
				phase.arrive_and_wait();
				feature.ApplySettingsPatch({ { "Range", 2048 + iteration } });
				phase.arrive_and_wait();
			}
		});
		std::jthread enabledWriter([&] {
			for (int iteration = 0; iteration < Iterations; ++iteration) {
				phase.arrive_and_wait();
				feature.SetPerformanceCostMeasurementEnabled(true);
				phase.arrive_and_wait();
			}
		});
		bool preserved = true;
		for (int iteration = 0; iteration < Iterations; ++iteration) {
			feature.SetSettings({});
			phase.arrive_and_wait();
			phase.arrive_and_wait();
			const auto settings = feature.GetSettings();
			preserved &= settings.Range == 2048 + iteration && settings.Enabled && feature.requestedEnabled.load(std::memory_order_acquire);
		}
		rangeWriter.join();
		enabledWriter.join();
		Require(preserved, "Concurrent partial edits and performance toggles must preserve both requested fields");

		const auto before = feature.GetSettings();
		bool rejected = false;
		try {
			feature.ApplySettingsPatch({ { "Enabled", false }, { "Range", -1 } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected && feature.GetSettings() == before && feature.requestedEnabled.load(),
			"Rejected patches must preserve the requested snapshot and loader admission atomically");
		std::puts("Terrain tessellation concurrent settings publication passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
