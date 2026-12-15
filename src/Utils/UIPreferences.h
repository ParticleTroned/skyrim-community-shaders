#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace UIPreferences
{
	/** Only these non-rendering preferences are saved independently of graphics edits. */
	inline bool Owns(std::string_view section, std::string_view key)
	{
		return (section == "Menu" && (key == "SkipConstraintWarning" || key == "SkipClearCacheConfirmation" || key == "ShowFeaturePerformanceCounters")) ||
		       (section == "Performance Overlay" && key == "ShowInOverlay");
	}

	/** Reject unknown fields and non-boolean values before applying or saving a patch. */
	inline bool Valid(const nlohmann::json& patch)
	{
		if (!patch.is_object() || patch.empty())
			return false;
		for (const auto& [section, values] : patch.items()) {
			if (!values.is_object() || values.empty())
				return false;
			for (const auto& [key, value] : values.items())
				if (!Owns(section, key) || !value.is_boolean())
					return false;
		}
		return true;
	}

	/** Ignore staged UI edits only; bulk preset/default changes retain their normal save contract. */
	inline bool SettingsEqual(std::string_view section, const nlohmann::json& left, const nlohmann::json& right, const nlohmann::json& pending)
	{
		if ((section != "Menu" && section != "Performance Overlay") || !left.is_object() || !right.is_object())
			return left == right;
		const auto owner = pending.find(std::string(section));
		const auto isPending = [&](const std::string& key, const nlohmann::json& value) {
			if (!Owns(section, key) || owner == pending.end())
				return false;
			const auto staged = owner->find(key);
			return staged != owner->end() && *staged == value;
		};
		for (const auto& [key, value] : left.items()) {
			if (isPending(key, value))
				continue;
			const auto other = right.find(key);
			if (other == right.end() || *other != value)
				return false;
		}
		for (const auto& [key, value] : right.items()) {
			(void)value;
			if (!left.contains(key))
				return false;
		}
		return true;
	}
}
