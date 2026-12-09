#include "Features/SkySyncSettings.h"
#include "Presets/LocationSkyLighting.h"
#include "Presets/LookSceneRuntime.h"
#include "Presets/LookScenes.h"
#include "Presets/SceneNumericRanges.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_set>
using Presets::Json;
namespace RE
{
	struct Form
	{
		std::string key = "0x1~Test.esm";
	};
	inline Form world{ "0x10~Test.esm" }, location{ "0x2~Test.esm" };
	inline bool locationContext = false;
	struct PlayerCharacter
	{
		static PlayerCharacter* GetSingleton()
		{
			static PlayerCharacter player;
			return &player;
		}
		Form* GetParentCell()
		{
			static Form cell;
			return &cell;
		}
		Form* GetWorldspace() { return locationContext ? &world : nullptr; }
		Form* GetCurrentLocation() { return locationContext ? &location : nullptr; }
	};
}
namespace globals
{
	namespace features
	{
		struct Balance
		{
			struct Settings
			{
				bool smoothSameCellSceneChanges = false;
			} settings;
		} adaptiveBrightness;
	}

	struct State
	{
		bool isLoadingMenuOpen = false, isMainMenuOpen = false, isMapMenuOpen = false;
		float timer = 100;
		uint32_t frameCount = 0;
	} stateStorage;
	inline State* state = &stateStorage;
	namespace game
	{
		struct Climate
		{
			struct Timing
			{
				struct Period
				{
					int begin = 30, end = 60;
				} sunrise, sunset;
			} timing;
		};
		struct Sky
		{
			Climate* currentClimate = nullptr;
			float currentGameHour = 12;
		} skyStorage;
		inline Sky* sky = &skyStorage;
		struct Calendar
		{
			struct Hour
			{
				float value = 12;
			} hour;
			Hour* gameHour = &hour;
		} calendarStorage;
		inline Calendar* calendar = &calendarStorage;
	}
}
namespace Util
{
	inline bool interior = false;
	bool IsInterior() { return interior; }
	std::string GetFormFileKey(const RE::Form* form) { return form->key; }
	template <class Visitor>
	void VisitLocationLayers(RE::Form*, RE::Form* location, RE::Form* cell, Visitor visit)
	{
		if (location)
			visit(location);
		visit(cell);
	}
}
struct WeatherManager
{
	bool active = true;
	struct Current
	{
		RE::Form* currentWeather = nullptr;
		RE::Form* lastWeather = nullptr;
		float lerpFactor = 1;
	};
	static WeatherManager* GetSingleton()
	{
		static WeatherManager manager;
		return &manager;
	}
	Current GetCurrentWeathers() { return {}; }
	bool HasActiveVariablesForFeature(const std::string&) const { return active; }
};
struct SceneSettingsManager
{
	static std::vector<std::string> GetInteriorRelevantFeatureNames();
	bool paused = false;
	static SceneSettingsManager* GetSingleton()
	{
		static SceneSettingsManager manager;
		return &manager;
	}
	bool IsFeaturePaused(const std::string&) const { return paused; }
	Json ExportLookLayer() const { return Util::interior && !paused ? Json{ { "Skylighting", { { "MinDiffuseVisibility", .2f } } } } : Json::object(); }
};
struct Feature
{
	static std::vector<std::string> GetLoadedFeatureNames() { return { "Skin", "SubsurfaceScattering", "GrassLighting", "TerrainHelper" }; }
	Json settings = { { "MinDiffuseVisibility", .1f } };
	std::string name;
	unsigned loads = 0, saves = 0;
	std::set<unsigned> failLoads;
	bool normalizeOnSave = false;
	bool loaded = true, throwNext = false;
	static Feature* FindFeatureByShortName(const std::string& name)
	{
		static std::map<std::string, Feature> registry;
		auto& feature = registry[name];
		feature.name = name;
		return &feature;
	}
	void SaveSettings(Json& value)
	{
		++saves;
		if (normalizeOnSave)
			settings["value"] = std::max(0, settings.at("value").get<int>());
		value = settings;
	}
	void SaveBaseSettings(Json& value)
	{
		value = settings;
		if (Util::interior && name == "Skylighting")
			value["MinDiffuseVisibility"] = .1f;
		Presets::LookSceneRuntime::OverlayBase(name, value);
	}
	void LoadSettings(Json& value)
	{
		++loads;
		settings = value;
		if (throwNext || failLoads.contains(loads)) {
			throwNext = false;
			throw std::runtime_error("Simulated partial feature failure");
		}
	}
};
namespace logger
{
	template <class... Args>
	void error(Args&&...)
	{}
	inline void warn(const char*) {}
}
#include "look_scene_runtime_under_test.h"
void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}

#include "look_scene_apply_test.h"

void CheckPreparationGates()
{
	using namespace Presets::LookSceneRuntime;
	auto* feature = Feature::FindFeatureByShortName("Skylighting");
	Presets::LookPack pack;
	pack.scenes["TimeOfDay/Day"] = { { "Skylighting", { { "MinDiffuseVisibility", .3f } } } };
	SceneSettingsManager::GetSingleton()->paused = true;
	Use(&pack);
	++globals::state->frameCount;
	Update();
	Require(!previousFields.at("Skylighting").flattened && fieldAddresses.empty(), "Paused features must not flatten or parse their fields");
	SceneSettingsManager::GetSingleton()->paused = false;
	WeatherManager::GetSingleton()->active = false;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(!previousFields.at("Skylighting").flattened && fieldAddresses.empty(), "Inactive weather reapplication must not prepare fields");
	WeatherManager::GetSingleton()->active = true;
	feature->loaded = false;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(!previousFields.at("Skylighting").flattened && fieldAddresses.empty(), "Unloaded features must not prepare fields");
	feature->loaded = true;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(previousFields.at("Skylighting").flattened && feature->settings["MinDiffuseVisibility"] == .3f,
		"Eligible cached features must prepare and apply their retained values");
	Use(nullptr);
}

void CheckPreparedFields()
{
	using namespace Presets::LookSceneRuntime;
	Util::interior = false;
	auto* feature = Feature::FindFeatureByShortName("Skylighting");
	const Json authored = { { "MinDiffuseVisibility", .1f }, { "a/b", { { "~value", 2.f } } },
		{ "vector", Json::array({ 3.f, 4.f }) }, { "untouched", true } };
	feature->settings = authored;
	Presets::LookPack pack;
	pack.scenes["TimeOfDay/Day"] = { { "Skylighting", { { "MinDiffuseVisibility", .3f },
														  { "a/b", { { "~value", 6.f } } }, { "vector", Json::array({ 7.f, 8.f }) } } } };
	pack.scenes["TimeOfDay/Night"] = { { "Skylighting", { { "MinDiffuseVisibility", .5f } } } };
	Use(&pack);
	++globals::state->frameCount;
	Update();
	Require(feature->settings["a/b"]["~value"] == 6.f && feature->settings["vector"][1] == 8.f,
		"Prepared fields must preserve JSON escaping and array indices");
	const auto* address = &FieldAddress("/a~1b/~0value");
	const auto addressCount = fieldAddresses.size();
	const auto loads = feature->loads;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(feature->loads == loads && &FieldAddress("/a~1b/~0value") == address && fieldAddresses.size() == addressCount,
		"Unchanged cached application must reuse field paths without reloading settings");
	feature->settings["a/b"]["~value"] = 20.f;
	feature->settings["vector"][0] = 30.f;
	feature->settings["untouched"] = false;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["a/b"]["~value"] == 6.f && feature->settings["vector"][0] == 7.f && !feature->settings["untouched"].get<bool>(),
		"Cached reapplication must restore controlled fields and preserve unrelated edits");
	Json exported = feature->settings;
	OverlayBase("Skylighting", exported);
	Require(exported["a/b"] == authored["a/b"] && exported["vector"] == authored["vector"],
		"Base exports must use authored values for prepared field paths");
	SceneSettingsManager::GetSingleton()->paused = true;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["a/b"] == authored["a/b"] && !Controls("Skylighting"), "Pausing must release cached ownership");
	SceneSettingsManager::GetSingleton()->paused = false;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["a/b"]["~value"] == 6.f && Controls("Skylighting", "vector"), "Resuming must reapply cached fields");
	globals::game::calendarStorage.hour.value = 22;
	lastTick = {};
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .5f && feature->settings["vector"] == authored["vector"] && !Controls("Skylighting", "vector"),
		"Context changes must replace prepared fields and release absent paths");
	Use(nullptr);
	Require(fieldAddresses.empty() && feature->settings["a/b"] == authored["a/b"], "Profile replacement must restore values before clearing parsed paths");
	globals::game::calendarStorage.hour.value = 12;
	feature->settings = authored;
	auto* water = Feature::FindFeatureByShortName("Water");
	water->settings = { { "Value", 10.f } };
	pack.scenes.clear();
	pack.scenes["TimeOfDay/Day"] = { { "Skylighting", { { "MinDiffuseVisibility", .3f } } }, { "Water", { { "Value", 20.f } } } };
	Use(&pack);
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .3f && water->settings["Value"] == 20.f, "Multi-feature prepared application failed");
	WeatherManager::GetSingleton()->active = false;
	feature->settings["MinDiffuseVisibility"] = .7f;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .7f, "Features without active weather variables must retain the cached-apply gate");
	WeatherManager::GetSingleton()->active = true;
	water->settings["Value"] = 50.f;
	water->throwNext = true;
	lastTick = std::chrono::steady_clock::now();
	++globals::state->frameCount;
	Update();
	Require(!Error().empty() && feature->settings == authored && water->settings["Value"] == 10.f && !Controls("Skylighting") && !Controls("Water"),
		"Cached partial failure must roll back all features and restore authored ownership");
	Use(nullptr);
}
void CheckLocationSkyLighting()
{
	using namespace Presets;
	using namespace Presets::LookSceneRuntime;
	std::string error;
	Require(LocationSkyLighting::Validate(Json::object(), error), "Empty sky overrides must inherit");
	for (const auto& field : LocationSkyLighting::Fields) {
		for (const float bound : { field.minimum, field.maximum })
			Require(LocationSkyLighting::Validate({ { std::string(field.name), bound } }, error), "Sky override boundary rejected");
		Require(!LocationSkyLighting::Validate({ { std::string(field.name), field.maximum + 1 } }, error), "Sky override above bound accepted");
	}
	for (const auto& field : SkySyncSettings::Numbers) {
		const auto key = std::string(field.name);
		for (const float bound : { field.minimum, field.maximum }) {
			const Json value = field.integer ? Json(static_cast<int>(bound)) : Json(bound);
			Require(SkySyncSettings::Validate({ { key, value } }, error), "Sky setting boundary rejected");
		}
		for (const Json& invalid : std::vector<Json>{ field.minimum - 1, field.maximum + 1, true, nullptr, "1", std::numeric_limits<double>::infinity() })
			Require(!SkySyncSettings::Validate({ { key, invalid } }, error), "Invalid sky setting accepted");
	}
	for (const auto key : SkySyncSettings::Booleans) {
		Require(SkySyncSettings::Validate({ { std::string(key), false } }, error), "False sky setting rejected");
		Require(!SkySyncSettings::Validate({ { std::string(key), 0 } }, error), "Integer boolean accepted");
	}
	Require(!SkySyncSettings::Validate({ { "HorizonElevation", -1 }, { "Unknown", true } }, error), "Mixed valid/invalid edit accepted");
	Require(!SkySyncSettings::Validate(Json::object(), error), "Empty settings edit accepted");
	for (uint64_t pattern : { 0x7ff8000000000000ull, 0x7ff0000000000001ull, 0x7ff0000000000000ull, 0xfff0000000000000ull }) {
		volatile uint64_t bits = pattern;
		const double invalid = std::bit_cast<double>(static_cast<uint64_t>(bits));
		Require(!SkySyncSettings::Validate({ { "HorizonElevation", invalid } }, error), "Nonfinite sky setting accepted");
		Require(!LocationSkyLighting::Validate({ { "HorizonElevation", invalid } }, error), "Nonfinite location setting accepted");
	}
	Require(LocationSkyLighting::Validate({ { "MinShadowElevation", 45.f }, { "HorizonFadeHours", 0.f } }, error), "Inclusive sky bounds rejected");
	Json packAppearance{ { "locationOverrides", Json::array({ { { "key", "0x1~Test.esm" },
													{ "skyLighting", { { "MinShadowElevation", 4.f } } } } }) } };
	auto inherited = packAppearance;
	inherited["locationOverrides"][0]["skyLighting"] = Json::object();
	const auto savedEdits = Json::parse(PersonalSettings("AdaptiveBrightness", inherited, packAppearance).dump());
	Overlay(packAppearance, SelectDomain("AdaptiveBrightness", savedEdits, SettingsDomain::Appearance));
	Require(packAppearance == inherited, "Saving and reloading an inherit reset must not resurrect the pack's sky override");
	for (const auto& invalid : std::vector<Json>{ Json::array(), { { "MinShadowElevation", -1 } },
			 { { "MinShadowElevation", 46 } }, { { "HorizonFadeHours", 1.6 } }, { { "HorizonFadeHours", "1" } },
			 { { "SunPath", 1 } }, { { "MinShadowElevation", std::numeric_limits<double>::infinity() } } }) {
		Require(!LocationSkyLighting::Validate(invalid, error), "Invalid sky override accepted");
		const Json schema{ { "MinShadowElevation", 0.f }, { "HorizonFadeHours", 0.f } };
		for (const auto mode : { ValidationMode::ClosedPatch, ValidationMode::SettingsSnapshot })
			Require(!ValidatePatch(invalid, schema, error, "/AdaptiveBrightness/locationOverrides/0/skyLighting", mode),
				"Preset validation must reject invalid sky values before applying a profile");
	}

	const Json base{ { "SkySync", { { "MinShadowElevation", 1.f }, { "HorizonFadeHours", .7f } } } };
	LookSceneContext context;
	context.locations = { "parent", "child" };
	context.periods = { 0, 0, 1, 0, 0, 0 };
	std::map<std::string, Json> packLayers{
		{ "Locations/child/Day", { { "SkySync", { { "HorizonFadeHours", 1.f } } } } }
	};
	std::map<std::string, Json> personal{
		{ "parent", { { "SkySync", { { "MinShadowElevation", 3.f }, { "HorizonFadeHours", .2f } } } } },
		{ "child", { { "SkySync", { { "MinShadowElevation", 4.f } } } } }
	};
	auto resolved = ResolveLookLocations(packLayers, context, base, {}, personal);
	Require(resolved["SkySync"]["MinShadowElevation"] == 4.f && resolved["SkySync"]["HorizonFadeHours"] == 1.f,
		"Personal settings must respect narrower pack scopes and preserve periodic settings");
	personal.erase("child");
	resolved = ResolveLookLocations(packLayers, context, base, {}, personal);
	Require(resolved["SkySync"]["MinShadowElevation"] == 3.f, "Reset must inherit the broader location");

	Util::interior = false;
	WeatherManager::GetSingleton()->active = false;
	auto* sky = Feature::FindFeatureByShortName("SkySync");
	sky->settings = base.at("SkySync");
	Use(nullptr);
	SetLocationOverrides({ { "0x1~test.esm", { { "SkySync", { { "MinShadowElevation", 4.f } } } } } });
	++globals::state->frameCount;
	Update();
	Require(sky->settings["MinShadowElevation"] == 4.f && sky->settings["HorizonFadeHours"] == .7f,
		"Saved locations must work without a selected pack and preserve omitted settings");
	Json exported;
	sky->SaveBaseSettings(exported);
	Require(exported == base.at("SkySync"), "Transient local lighting must not leak into the exported base");
	const auto loads = sky->loads;
	++globals::state->frameCount;
	Update();
	Require(sky->loads == loads, "Unchanged location must not reload Sky Sync each frame");
	Suspend();
	Require(sky->settings == base.at("SkySync"), "Settings transaction must restore inherited sky values");
	Resume();
	++globals::state->frameCount;
	Update();
	Require(sky->settings["MinShadowElevation"] == 4.f, "Location must resume after the settings transaction");
	SetLocationOverrides({ { "0x2~test.esm", { { "SkySync", { { "MinShadowElevation", 4.f } } } } } });
	++globals::state->frameCount;
	Update();
	Require(sky->settings == base.at("SkySync"), "A nonmatching location must restore the inherited values");
	SetLocationOverrides({});
	++globals::state->frameCount;
	Update();
	Require(sky->settings == base.at("SkySync") && !Controls("SkySync"), "Disabling or deleting overrides must release ownership");
	Use(nullptr);
	WeatherManager::GetSingleton()->active = true;
}

void CheckSameCellTransitions()
{
	using namespace Presets::LookSceneRuntime;
	Util::interior = false;
	RE::locationContext = true;
	RE::location.key = "0x2~Test.esm";
	auto* feature = Feature::FindFeatureByShortName("Skylighting");
	feature->settings = { { "MinDiffuseVisibility", .1f } };
	Presets::LookPack pack;
	pack.scenes["Locations/0x2~Test.esm"] = { { "Skylighting", { { "MinDiffuseVisibility", .2f } } } };
	pack.scenes["Locations/0x3~Test.esm"] = { { "Skylighting", { { "MinDiffuseVisibility", .8f } } } };
	const auto tick = [&] {
		lastTick = {};
		++globals::state->frameCount;
		Update();
		Require(Error().empty(), "Transition must not fail");
	};
	Use(&pack);
	tick();
	Require(feature->settings["MinDiffuseVisibility"] == .2f, "Initial context is immediate");
	RE::location.key = "0x3~Test.esm";
	tick();
	Require(feature->settings["MinDiffuseVisibility"] == .8f, "Default-off same-cell change is immediate");
	globals::features::adaptiveBrightness.settings.smoothSameCellSceneChanges = true;
	RE::location.key = "0x2~Test.esm";
	tick();
	Require(sameCellTransition && feature->settings["MinDiffuseVisibility"] == .8f, "Enabled fade starts at the previous layer");
	globals::state->timer += 2.5f;
	tick();
	Require(std::abs(feature->settings["MinDiffuseVisibility"].get<double>() - .5) < 1.e-6, "Halfway transition blends normalized endpoints");
	globals::features::adaptiveBrightness.settings.smoothSameCellSceneChanges = false;
	tick();
	Require(!sameCellTransition && feature->settings["MinDiffuseVisibility"] == .2f, "Disabling applies the destination immediately");
	globals::features::adaptiveBrightness.settings.smoothSameCellSceneChanges = true;
	RE::location.key = "0x3~Test.esm";
	tick();
	Suspend();
	Resume();
	tick();
	Require(!sameCellTransition && feature->settings["MinDiffuseVisibility"] == .8f, "Resuming must not resurrect a previous fade");
	RE::location.key = "0x2~Test.esm";
	tick();
	RE::world.key = "0x11~Test.esm";
	tick();
	Require(!sameCellTransition && feature->settings["MinDiffuseVisibility"] == .2f, "Worldspace change cancels an active fade even with the same location chain");
	const auto activeLayers = layers;
	auto invalid = pack;
	invalid.scenes["TimeOfDay/Day"] = { { "CloudShadows", { { "Opacity", std::numeric_limits<double>::quiet_NaN() } } } };
	bool rejected = false;
	try {
		Use(&invalid);
	} catch (const std::invalid_argument&) {
		rejected = true;
	}
	Require(rejected && layers == activeLayers, "Invalid normalization must retain the previous active pack");
	Use(nullptr);
	RE::locationContext = false;
	RE::world.key = "0x10~Test.esm";
	globals::features::adaptiveBrightness.settings.smoothSameCellSceneChanges = false;
}

int main()
try {
	using namespace Presets::LookSceneRuntime;
	Require(SceneSettingsManager::GetInteriorRelevantFeatureNames() == std::vector<std::string>{ "Skin", "SubsurfaceScattering" },
		"Interior settings offer Advanced Skin beside diffusion while excluding exterior-only features");
	auto* feature = Feature::FindFeatureByShortName("Skylighting");
	Presets::LookPack pack;
	pack.scenes["TimeOfDay/Day"] = { { "Skylighting", { { "MinDiffuseVisibility", .3f } } } };
	Use(&pack);
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .3f, "native period applies");
	Json exported;
	feature->SaveBaseSettings(exported);
	Require(exported["MinDiffuseVisibility"] == .1f, "exports exclude transient period value");
	Suspend();
	Suspend();
	Require(feature->settings["MinDiffuseVisibility"] == .1f, "transaction restores authored settings");
	Resume();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .1f, "nested transaction remains suspended");
	Resume();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .3f, "scene ownership resumes");
	Suspend();
	SceneSettingsManager::GetSingleton()->paused = true;
	Resume();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .1f && !Controls("Skylighting"), "pause releases scene controls");
	Suspend();
	SceneSettingsManager::GetSingleton()->paused = false;
	Resume();
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .3f, "scene controls resume after pause");
	globals::state->isMapMenuOpen = true;
	feature->settings["MinDiffuseVisibility"] = .7f;
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .7f, "map freezes context evaluation");
	globals::state->isMapMenuOpen = false;
	++globals::state->frameCount;
	Update();
	Require(feature->settings["MinDiffuseVisibility"] == .3f, "cached scene reasserts after weather writes");
	Use(nullptr);
	Require(feature->settings["MinDiffuseVisibility"] == .1f, "clearing profile restores base");
	feature->throwNext = true;
	Use(&pack);
	++globals::state->frameCount;
	Update();
	Require(!Error().empty() && feature->settings["MinDiffuseVisibility"] == .1f, "partial apply failure rolls back and reports");
	Use(nullptr);
	Require(Error().empty(), "new profile clears failed scene state");
	Util::interior = true;
	feature->settings["MinDiffuseVisibility"] = .2f;
	pack.scenes.clear();
	pack.scenes["Locations/0x1~Test.esm"] = { { "Skylighting", { { "MinDiffuseVisibility", .4f } } } };
	Use(&pack);
	++globals::state->frameCount;
	Update();
	feature->SaveBaseSettings(exported);
	Require(feature->settings["MinDiffuseVisibility"] == .4f && exported["MinDiffuseVisibility"] == .1f, "indoor place rules keep exterior authoring separate");
	Use(nullptr);
	Require(feature->settings["MinDiffuseVisibility"] == .2f, "clearing place restores interior layer");
	CheckPreparedFields();
	CheckPreparationGates();
	LookSceneApplyTests::Run();
	CheckLocationSkyLighting();
	CheckSameCellTransitions();
	std::cout << "Visuals scene transaction and restoration tests passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
