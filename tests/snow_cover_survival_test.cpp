#include <algorithm>
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace RE
{
	struct Position
	{
		float x = 0, y = 0, z = 2;
	};
	struct PlayerCharacter
	{
		static PlayerCharacter* GetSingleton()
		{
			static PlayerCharacter player;
			return &player;
		}
		Position GetPosition() const { return {}; }
	};
}
namespace Util
{
	bool interior = false;
	bool IsInterior() { return interior; }
}

struct SnowCover
{
	static constexpr float SurvivalSnowOn = 0.5f, SurvivalSnowOff = 0.4f;
	bool survivalEnabled = true, survivalGlobal = true, published = false;
	std::atomic<bool> active{ true }, survivalSnowy{ false };
	float survivalSnowAmount = 0, timeSnowing = 0, snowingDensity = 500;
	struct WorldSettings
	{
		bool EnableSnowCover = true, SnowfallOnly = false;
		RE::Position mapScale{}, mapOffset{};
		float mapZscale = 100, BlendSmoothness = 1;
	} wsettings;
	struct
	{
		WorldSettings wsettings;
		float SeasonalAltitude = 0;
	} perFrame;
	struct
	{
		float SnowHeightOffset = 0;
	} settings;
	struct
	{
		bool available = true;
		int reads = 0;
		bool ContainsSample(float, float) const { return available; }
		float Sample(float, float)
		{
			++reads;
			return 0.5f;
		}
	} snowMap;
	void UpdateSurvival();
	void PublishSurvival(bool snowy) { published = snowy; }
};

#include "snow_survival_under_test.h"

int main()
try {
	auto require = [](bool condition, const char* message) {
		if (!condition)
			throw std::runtime_error(message);
	};
	SnowCover snow;
	snow.UpdateSurvival();
	require(snow.published && snow.snowMap.reads == 1, "Legacy seasonal snow stopped contributing Survival cold");
	snow.wsettings.SnowfallOnly = true;
	snow.UpdateSurvival();
	require(!snow.published && snow.survivalSnowAmount == 0, "Disabled seasonal coverage still contributed Survival cold");
	require(snow.snowMap.reads == 1, "Snowfall-only Survival sampled the unused snow map");
	snow.snowMap.available = false;
	snow.timeSnowing = 1;
	snow.UpdateSurvival();
	require(snow.published, "Snowfall-only Survival depended on a readable snow map");
	snow.timeSnowing = -1;
	snow.UpdateSurvival();
	require(!snow.published && snow.survivalSnowAmount == 0, "Melted weather snow retained Survival cold");
	snow.timeSnowing = 1;
	snow.wsettings.SnowfallOnly = false;
	snow.UpdateSurvival();
	require(!snow.published, "Legacy mode lost its readable-map requirement");
	snow.wsettings.SnowfallOnly = true;
	for (auto* enabled : { &snow.survivalEnabled, &snow.survivalGlobal, &snow.perFrame.wsettings.EnableSnowCover }) {
		*enabled = false;
		snow.UpdateSurvival();
		require(!snow.published, "Snowfall-only Survival bypassed an enable guard");
		*enabled = true;
	}
	Util::interior = true;
	snow.UpdateSurvival();
	require(!snow.published, "An interior retained snowfall Survival cold");
	Util::interior = false;
	snow.active = false;
	snow.UpdateSurvival();
	require(!snow.published, "Inactive Snow Cover published Survival cold");
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
