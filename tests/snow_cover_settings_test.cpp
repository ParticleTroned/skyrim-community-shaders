#include "Features/SnowCover/Config.h"

#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using SnowConfig::json;
using SnowConfig::Overrides;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	template <class Operation>
	void Reject(Operation operation)
	{
		try {
			operation();
		} catch (const std::exception&) {
			return;
		}
		throw std::runtime_error("Invalid snow settings were accepted");
	}

	json World(const char* name)
	{
		std::ifstream input(std::string("features/Snow Cover/Shaders/SnowCover/") + name + ".json");
		json result = { { "WeatherFadeStart", 60000.0f }, { "WeatherFadeEnd", 150000.0f },
			{ "ObjectFadeStart", 6144.0f }, { "ObjectFadeEnd", 9192.0f } };
		result.update(json::parse(input));
		result["EnableSnowCover"] = result.value("EnableSnowCover", true);
		result["UseLandscapeSnowColor"] = result.value("UseLandscapeSnowColor", true);
		result["SnowfallOnly"] = result.value("SnowfallOnly", false);
		return result;
	}

	json Saved(const Overrides& overrides)
	{
		json result = { { "Enable", 1 }, { "SnowHeightOffset", -500.0f } };
		overrides.Save(result);
		return result;
	}
}

int main()
try {
	Require(SnowConfig::Schemas().at("world").at("properties").at("UseLandscapeSnowColor").at("default") == true, "Snow source matching must default on");
	const auto base = World("Tamriel");
	const auto other = World("WhiterunWorld");
	Require(SnowConfig::Schemas().at("world").at("properties").at("SnowfallOnly").at("default") == false, "Legacy snow coverage must remain the default");
	const auto disabledMatch = Overrides::Load({ { "Global", { { "UseLandscapeSnowColor", false } } } });
	Require(disabledMatch.Resolve(base, "Tamriel").at("UseLandscapeSnowColor") == false, "Explicitly saved off must survive the new default");
	const auto legacy = Overrides::Load({ { "Enable", 1 }, { "SnowHeightOffset", -500.0f } });
	for (const auto* name : { "Tamriel", "WhiterunWorld", "MarkarthWorld", "RiftenWorld", "WindhelmWorld", "SolitudeWorld" }) {
		const auto installed = World(name);
		Require(legacy.Resolve(installed, name) == installed, "Legacy appearance changed without personal edits");
		SnowConfig::ValidateWorld(installed);
	}

	auto overrides = legacy;
	auto global = base;
	global["SnowingSpeed"] = 2.5f;
	global["SnowfallOnly"] = true;
	global["MainSpec"] = 0.3f;
	global["WeatherFadeStart"] = 75000.0f;
	global["MapZscale"] = 42.0f;
	global["EnableSnowCover"] = false;
	overrides.Edit("Tamriel", true, base, global);
	Require(!overrides.global.contains("MapZscale") && !overrides.global.contains("EnableSnowCover"), "Regional controls leaked globally");
	Require(overrides.global.at("WeatherFadeEnd") == base.at("WeatherFadeEnd"), "Range endpoints were split");
	Require(overrides.Resolve(other, "WhiterunWorld").at("MainSpec") == 0.3f, "Global edit did not reach another world");
	Require(overrides.Resolve(other, "WhiterunWorld").at("SnowfallOnly") == true, "Global snowfall-only mode did not reach another world");
	Require(overrides.Resolve(other, "WhiterunWorld").at("MapZscale") == other.at("MapZscale"), "A world lost its map");

	const auto inherited = overrides.Resolve(base, "Tamriel");
	auto local = inherited;
	local["MainSpec"] = 0.8f;
	local["SnowfallOnly"] = false;
	local["MapZscale"] = 50000.0f;
	local["EnableSnowCover"] = false;
	overrides.Edit("Tamriel", false, inherited, local);
	Require(overrides.Resolve(base, "Tamriel") == local, "Regional edits did not override global values");
	Require(overrides.Resolve(base, "Tamriel", false) == inherited, "Global editor included regional overrides");
	Require(!overrides.regions.at("Tamriel").contains("SnowingSpeed"), "An unedited control was frozen regionally");
	const auto serialized = Saved(overrides);
	const auto reloaded = Overrides::Load(json::parse(serialized.dump()));
	Require(Saved(reloaded) == serialized, "Save/reload dropped personal edits");
	Require(reloaded.Resolve(base, "Tamriel") == local, "Region changed after reload");
	Require(reloaded.Resolve(other, "WhiterunWorld").at("SnowingSpeed") == 2.5f, "Global setting changed after travel/reload");
	Require(reloaded.Resolve(other, "WhiterunWorld").at("SnowfallOnly") == true, "Save/reload lost global snowfall-only mode");

	overrides.UseGlobal("Tamriel");
	const auto reset = overrides.Resolve(base, "Tamriel");
	Require(reset.at("MainSpec") == 0.3f, "Use global did not restore inheritance");
	Require(reset.at("SnowfallOnly") == true, "Use global retained a regional snow mode");
	Require(reset.at("MapZscale") == 50000.0f && reset.at("EnableSnowCover") == false, "Use global erased region eligibility or map");
	overrides.global = json::object();
	Require(overrides.Resolve(base, "Tamriel").at("MainSpec") == base.at("MainSpec"), "Reset global did not restore installed appearance");
	overrides.regions.clear();
	Require(overrides.Resolve(base, "Tamriel") == base, "Reset region did not restore installed values");

	const auto clean = Saved(overrides);
	auto invalid = base;
	invalid["MainTexture"] = "../outside";
	overrides.Edit("Tamriel", false, base, invalid);
	const auto draft = Saved(overrides);
	Require(draft != clean, "Invalid draft was invisible to dirty detection");
	Reject([&] { Overrides::Load(draft); });
	Reject([&] { SnowConfig::ValidateWorld(overrides.Resolve(base, "Tamriel")); });
	Require(Overrides::Load(clean).Resolve(base, "Tamriel") == base, "Rejected draft altered the saved baseline");
	overrides.Edit("Tamriel", false, invalid, base);
	Overrides::Load(Saved(overrides));

	Reject([] { Overrides::Load({ { "Global", { { "MapTexture", "map" } } } }); });
	Reject([] { Overrides::Load({ { "Global", { { "MinAngle", 0.4f } } } }); });
	Reject([] { Overrides::Load({ { "Global", { { "MinAngle", 0.8f }, { "MaxAngle", 0.4f } } } }); });
	Reject([] { Overrides::Load({ { "Global", { { "SnowingSpeed", std::numeric_limits<float>::infinity() } } } }); });
	Reject([] { Overrides::Load({ { "Global", { { "Unknown", true } } } }); });
	Reject([] { Overrides::Load({ { "Global", { { "SnowfallOnly", 1 } } } }); });
	Reject([] { Overrides::Load({ { "Regions", { { { "Worldspace", "../Tamriel" }, { "Settings", json::object() } } } } }); });
	Reject([] { Overrides::Load({ { "Regions", { { { "Worldspace", "Tamriel" } } } } }); });
	json duplicates = { { "Regions", json::array() } };
	const json region = { { "Worldspace", "Tamriel" }, { "Settings", json::object() } };
	duplicates["Regions"].push_back(region);
	duplicates["Regions"].push_back(region);
	Reject([&] { Overrides::Load(duplicates); });
	json tooMany = { { "Regions", json::array() } };
	for (int i = 0; i < 513; ++i)
		tooMany["Regions"].push_back({ { "Worldspace", "Region" + std::to_string(i) }, { "Settings", json::object() } });
	Reject([&] { Overrides::Load(tooMany); });
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
