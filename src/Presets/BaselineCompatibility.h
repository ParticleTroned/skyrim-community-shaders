#pragma once

#include "SettingsDomains.h"
#include <utility>
#include <vector>

namespace Presets::BaselineCompatibility
{
	/** Removes incompatible baseline fields, retaining their values for export and reporting each reason. */
	inline Json PruneUnsupportedSettings(const Json& schema, Json& values, std::vector<std::string>& ignored, const std::string& path)
	{
		Json removed = Json::object();
		if (!schema.is_object() || !values.is_object())
			return removed;
		for (auto it = values.begin(); it != values.end();) {
			const auto childPath = path + "/" + it.key();
			const auto known = schema.find(it.key());
			std::string error;
			if (known == schema.end()) {
				error = "Unrecognized setting: " + childPath;
			} else if (it->is_object() && known->is_object() && !IsDynamicSettingsMap(childPath)) {
				auto nested = PruneUnsupportedSettings(*known, it.value(), ignored, childPath);
				if (!nested.empty()) {
					removed[it.key()] = std::move(nested);
					if (it->empty()) {
						it = values.erase(it);
						continue;
					}
				}
				++it;
				continue;
			} else if (ValidatePatch(it.value(), *known, error, childPath)) {
				++it;
				continue;
			}
			// Arrays remain atomic so rejection cannot shift authored indices or location identities.
			ignored.push_back(std::move(error));
			removed[it.key()] = std::move(it.value());
			it = values.erase(it);
		}
		return removed;
	}
}
