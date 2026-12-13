#include "Features/DetailMaps/SettingsState.h"

#include <atomic>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

using json = nlohmann::json;
struct DetailMaps
{
	using Settings = DetailMapsConfig::Settings;
	struct ContentStatus
	{
		size_t setCount = 8, ruleCount = 23;
		bool resourcesReady = true;
		std::vector<std::string> errors;
		std::string resourceError;
	};
	bool loaded = true;
	DetailMapsConfig::SettingsState settingsState;
	std::atomic_bool contentReady{ false }, reloadRequested{ false };
	std::atomic_uint32_t lastPassCount{ 0 }, lastPendingShaders{ 0 }, lastMatchCount{ 0 };
	ContentStatus GetContentStatus() const { return {}; }
	json Control(const json& args);
};
#include "detail_maps_control_under_test.h"

int main()
{
	try {
		DetailMaps feature;
		auto state = feature.Control(json::object());
		if (state.at("ready") != false || state.at("setCount") != 8 || state.at("reloadPending") != false)
			throw std::runtime_error("Disabled status must be safe and accurately report its snapshot");
		bool rejected = false;
		try {
			feature.Control({ { "detailMapsOperation", "reload" } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		if (!rejected)
			throw std::runtime_error("Reload must reject a disabled feature");
		state = feature.Control({ { "detailMaps", { { "Enabled", true }, { "Tiling", 2 } } } });
		if (!feature.settingsState.Enabled() || state.at("settings").at("Tiling") != 2 || state.at("ready") != false)
			throw std::runtime_error("Enable must publish settings before content becomes ready");
		feature.contentReady.store(true);
		state = feature.Control({ { "detailMapsOperation", "reload" } });
		if (state.at("ready") != true || state.at("reloadPending") != true)
			throw std::runtime_error("Reload must queue work and report its pending state");
		rejected = false;
		try {
			feature.Control({ { "detailMaps", { { "Tiling", -1 } } } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		if (!rejected || feature.settingsState.Get().Tiling != 2)
			throw std::runtime_error("Rejected edits must preserve the last valid settings");
		std::cout << "Detail Maps control status, toggle, reload and invalid edits passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
