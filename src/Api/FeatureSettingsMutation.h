#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Feature.h"
#	include "Globals.h"
#	include "Menu.h"
#	include "Menu/PerformanceTuningRenderer.h"
#	include "Menu/SettingsActions.h"
#	include <functional>
#	include <nlohmann/json.hpp>

namespace CSX::Api
{
	/** Apply a main-thread developer control using the same locks and invalidation as its feature page. */
	inline nlohmann::json RunFeatureControl(Feature& feature, bool changing, bool resourcesChanged, const std::function<nlohmann::json()>& run)
	{
		using json = nlohmann::json;
		if (!changing)
			return run();
		if (!globals::menu || !globals::state)
			return { { "errorCode", "settings_unavailable" }, { "error", "CSX settings are unavailable." } };
		if (const auto* reason = MenuUI::GetFeatureMutationBlockReason(&feature))
			return { { "errorCode", "settings_locked" }, { "error", reason } };
		if (!globals::menu->PrepareSettingsMutation())
			return { { "errorCode", "settings_baseline_failed" }, { "error", "Could not preserve the saved settings baseline." } };
		json before;
		feature.SaveSettings(before);
		try {
			auto result = run();
			json after;
			feature.SaveSettings(after);
			if (before != after)
				globals::menu->RequestSettingsDirtyCheck();
			if (before != after || resourcesChanged)
				PerformanceTuningRenderer::NotifyFeatureSettingsChanged(&feature);
			return result;
		} catch (...) {
			// Reload failures can leave a changed resource set despite unchanged settings.
			globals::menu->RequestSettingsDirtyCheck();
			PerformanceTuningRenderer::NotifyFeatureSettingsChanged(&feature);
			throw;
		}
	}

}
#endif
