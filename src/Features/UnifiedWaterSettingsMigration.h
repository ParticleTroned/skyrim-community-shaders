#pragma once

#include <nlohmann/json.hpp>

#include <initializer_list>

namespace UnifiedWaterSettingsMigration
{
	/** Normalize one source before overlay or schema validation; explicit current values win. */
	inline bool MigrateShallowSurface(nlohmann::json& settings)
	{
		if (!settings.is_object())
			return false;
		bool changed = false;
		if (!settings.contains("ShallowWaterStrength")) {
			for (const auto* key : { "ShallowFallbackStrength", "DistantDepthFadeFarStrength" }) {
				if (const auto value = settings.find(key); value != settings.end()) {
					settings["ShallowWaterStrength"] = *value;
					changed = true;
					break;
				}
			}
			// Retired switches must not re-enable a deliberately disabled surface adjustment.
			bool disabled = settings.value("UseOpenShadersDepthBehaviour", false);
			for (const auto* key : { "ShallowFallbackMaxDistance", "ShoreConfirmationMaxDistance", "ShoreConfirmationCullDistance" }) {
				if (const auto value = settings.find(key); value != settings.end()) {
					disabled |= value->get<float>() <= 0.0f;
					break;
				}
			}
			if (disabled) {
				settings["ShallowWaterStrength"] = 0.0f;
				changed = true;
			}
		}
		for (const auto* key : { "ShallowFallbackStrength", "DistantDepthFadeFarStrength",
				 "UseOpenShadersDepthBehaviour", "ShallowFallbackMaxDistance", "ShoreConfirmationMaxDistance",
				 "ShoreConfirmationCullDistance", "DeepConnectionProbeReachUnits",
				 "DeepContextDepthUnits", "DeepContextTransitionUnits" })
			changed |= settings.erase(key) != 0;
		return changed;
	}
}
