#include "Menu/FeatureMutationTargets.h"
#include <functional>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>

using json = nlohmann::json;
struct Feature
{
	int value = 0;
	void SaveSettings(json& output) { output = { { "value", value } }; }
};
namespace globals
{
	struct Menu
	{
		bool baselineAvailable = true;
		int preparations = 0, dirtyChecks = 0;
		bool PrepareSettingsMutation()
		{
			++preparations;
			return baselineAvailable;
		}
		void RequestSettingsDirtyCheck() { ++dirtyChecks; }
	} menuState;
	auto* menu = &menuState;
	int stateValue;
	auto* state = &stateValue;
}
namespace MenuUI
{
	const char* blockReason = nullptr;
	const char* GetFeatureMutationBlockReason(Feature*) { return blockReason; }
}
struct PerformanceTuningRenderer
{
	static inline int invalidations = 0;
	static void NotifyFeatureSettingsChanged(Feature*) { ++invalidations; }
};
#include "feature_control_under_test.h"

int main()
{
	try {
		const auto check = [](bool condition, const char* message) {
			if (!condition)
				throw std::runtime_error(message);
		};
		Feature feature;
		for (const auto& target : MenuUI::featureMutationTargets) {
			const auto request = target.patchField.empty() ? json::object() : json{ { target.patchField, json::object() } };
			check(MenuUI::FindFeatureMutationTarget(target.action, request) == &target, "Menu mutation lost its feature owner");
			if (!target.patchField.empty())
				check(!MenuUI::FindFeatureMutationTarget(target.action, json::object()), "Read-only feature query became a mutation");
		}
		check(!MenuUI::FindFeatureMutationTarget("status", json::object()) &&
				  !MenuUI::FindFeatureMutationTarget("set_grass_optimizations_diagnostics_enabled", json::object()),
			"Inspection or diagnostic toggles acquired persistent feature locks");
		int calls = 0;
		auto inspect = [&]() -> json { ++calls; return { { "value", feature.value } }; };
		MenuUI::blockReason = "Measurement in progress";
		check(RunFeatureControl(feature, false, false, inspect).at("value") == 0 &&
				  calls == 1 && globals::menuState.preparations == 0,
			"Read-only status was blocked or started mutation work");
		check(RunFeatureControl(feature, true, false, inspect).at("errorCode") == "settings_locked" &&
				  calls == 1,
			"Measurement lock allowed a mutation");
		MenuUI::blockReason = nullptr;
		globals::menuState.baselineAvailable = false;
		check(RunFeatureControl(feature, true, false, inspect).at("errorCode") == "settings_baseline_failed" &&
				  calls == 1,
			"Baseline failure did not preserve settings");
		globals::menuState.baselineAvailable = true;
		RunFeatureControl(feature, true, false, inspect);
		check(!globals::menuState.dirtyChecks && !PerformanceTuningRenderer::invalidations,
			"No-op patch invalidated a valid comparison");
		RunFeatureControl(feature, true, false, [&]() -> json { feature.value = 1; return inspect(); });
		check(globals::menuState.dirtyChecks == 1 && PerformanceTuningRenderer::invalidations == 1,
			"Settings change retained stale results or was not marked dirty");
		RunFeatureControl(feature, true, true, inspect);
		check(globals::menuState.dirtyChecks == 1 && PerformanceTuningRenderer::invalidations == 2,
			"Reload did not invalidate results independently of saved settings");
		bool failed = false;
		try {
			RunFeatureControl(feature, true, true, []() -> json { throw std::runtime_error("reload failed"); });
		} catch (const std::runtime_error&) {
			failed = true;
		}
		check(failed && PerformanceTuningRenderer::invalidations == 3, "Failed reload was swallowed or retained stale results");
		globals::menu = nullptr;
		check(RunFeatureControl(feature, true, false, inspect).at("errorCode") == "settings_unavailable",
			"Missing menu accepted mutation");
		std::cout << "Feature control mutation guards passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
