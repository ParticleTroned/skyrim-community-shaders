#pragma once

#include "FeatureSettingsScope.h"
#include "LookScenes.h"
#include "SettingsDomains.h"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace Presets
{
	/** Stores one resolved selection without capturing personal edits from another feature. */
	inline void SetLookSelection(Json& state, const std::string& id, bool followsModlist)
	{
		state["csxLookSchema"] = 1;
		state["followModlist"] = followsModlist;
		state["baselinePackIds"] = id.empty() ? Json::array() : Json::array({ id });
		state["activePackId"] = id;
	}

	/** Reject unsupported saved schemas before a snapshot can replace their metadata. */
	inline bool ValidateSavedLookSchema(const Json& settings, std::string& error)
	{
		const auto state = settings.find("Presets");
		if (state == settings.end() || (state->is_object() && (!state->contains("csxLookSchema") || state->at("csxLookSchema") == 1)))
			return true;
		error = "The saved Visuals profile format is invalid or unsupported. Reload compatible settings before saving.";
		return false;
	}

	/** Keep explicit ownership while recording the latest value from every supported path. */
	inline void RefreshOwnedValues(Json& owned, const Json& current)
	{
		if (owned.is_object() && current.is_object()) {
			for (auto& [key, value] : owned.items())
				if (const auto found = current.find(key); found != current.end()) {
					if (IsCompleteSettingsMap(key))
						value = *found;
					else
						RefreshOwnedValues(value, *found);
				}
		} else if (!current.is_null())
			owned = current;
	}

	/** Identifies optional backend entries before inspecting their unsupported scene payload. */
	inline bool IsNeuralInteriorEdit(const Json& entry)
	{
		return entry.is_object() && entry.contains("feature") && entry.at("feature") == "NeuralRendering";
	}

	/** NR backend settings cannot participate in interior transitions, even with its runtime installed. */
	inline Json SupportedInteriorEdits(Json entries)
	{
		if (!entries.is_array() || entries.size() > 4096)
			throw std::runtime_error("Invalid personal interior edits");
		std::erase_if(entries.get_ref<Json::array_t&>(), IsNeuralInteriorEdit);
		return entries;
	}

	/** Filters interior entries without changing their pause state or silently accepting duplicate keys. */
	inline Json InteriorEditsForDomain(const Json& entries, bool appearance)
	{
		if (!entries.is_array() || entries.size() > 4096)
			throw std::runtime_error("Invalid personal interior edits");
		Json result = Json::array();
		std::set<std::pair<std::string, std::string>> keys;
		for (const auto& entry : entries) {
			if (IsNeuralInteriorEdit(entry))
				continue;
			const auto feature = entry.at("feature").get<std::string>();
			const auto key = entry.at("setting").get<std::string>();
			if (!keys.emplace(feature, key).second)
				throw std::runtime_error("Duplicate personal interior setting");
			const Json patch{ { key, entry.at("value") } };
			auto values = SelectDomain(feature, patch, appearance ? SettingsDomain::Appearance : SettingsDomain::Performance);
			if (!appearance)
				OverlayScene(values, SelectDomain(feature, patch, SettingsDomain::Local));
			if (!values.contains(key))
				continue;
			auto selected = entry;
			selected["value"] = values.at(key);
			result.push_back(std::move(selected));
		}
		return result;
	}

	/** Changes only appearance entries; interior performance and local choices remain shared. */
	inline Json ReplaceInteriorAppearance(const Json& current, const Json& profile)
	{
		auto result = InteriorEditsForDomain(current, false);
		std::map<std::pair<std::string, std::string>, size_t> indices;
		std::map<std::pair<std::string, std::string>, const Json*> previous;
		for (const auto& entry : current)
			if (!IsNeuralInteriorEdit(entry))
				previous.emplace(std::pair{ entry.at("feature").get<std::string>(), entry.at("setting").get<std::string>() }, &entry.at("value"));
		for (size_t i = 0; i < result.size(); ++i)
			indices.emplace(std::pair{ result[i].at("feature").get<std::string>(), result[i].at("setting").get<std::string>() }, i);
		for (const auto& entry : InteriorEditsForDomain(profile, true)) {
			const auto key = std::pair{ entry.at("feature").get<std::string>(), entry.at("setting").get<std::string>() };
			auto replacement = entry;
			if (const auto old = previous.find(key); old != previous.end())
				replacement["value"] = ReplaceAppearance(key.first, Json{ { key.second, *old->second } }, Json{ { key.second, entry["value"] } }).at(key.second);
			if (const auto found = indices.find(key); found != indices.end()) {
				// A shared entry's pause state also owns its performance fields.
				auto& existing = result[found->second];
				existing["value"] = std::move(replacement["value"]);
			} else
				result.push_back(std::move(replacement));
		}
		return result;
	}

	/** Keeps personal edits per profile; settings from unavailable features remain recoverable. */
	inline void StoreProfileEdits(Json& state, const std::string& id, const Json& appearance, const Json& baseline, const Json& interior)
	{
		auto& personal = state["csxProfiles"][id];
		auto& edits = personal["edits"];
		if (!edits.is_object())
			edits = Json::object();
		for (const auto& [feature, values] : appearance.items()) {
			if (auto manual = personal.find("manualEdits"); manual != personal.end() && manual->is_object())
				if (auto owned = manual->find(feature); owned != manual->end())
					RefreshOwnedValues(*owned, values);
			const auto delta = Difference(values, baseline.value(feature, Json::object()));
			if (delta.empty())
				edits.erase(feature);
			else
				edits[feature] = delta;
		}
		personal["interior"] = InteriorEditsForDomain(interior, true);
	}

	/** Replaces one feature's interior entries while retaining other saved owners. */
	inline void CopyFeatureInteriorEdits(Json& result, const Json& current, const std::string& feature)
	{
		if (!result.is_array())
			result = Json::array();
		std::erase_if(result.get_ref<Json::array_t&>(), [&](const Json& entry) { return entry.value("feature", "") == feature; });
		for (const auto& entry : current)
			if (entry.value("feature", "") == feature)
				result.push_back(entry);
	}

	/** Copies one feature's personal profile state without accepting another feature's edits. */
	inline void CopyFeatureProfileStateSection(Json& target, const Json& source, const std::string& feature)
	{
		if (!target.contains("Presets") || !source.contains("Presets"))
			return;
		auto& destination = target["Presets"];
		const auto& origin = source["Presets"];
		if (!destination.is_object() || !origin.is_object())
			return;
		const auto id = origin.value("activePackId", std::string{});
		if (id != destination.value("activePackId", std::string{}))
			return;
		const auto profiles = origin.find("csxProfiles");
		if (profiles == origin.end() || !profiles->is_object() || !profiles->contains(id))
			return;
		const auto& personal = profiles->at(id);
		const auto edits = personal.value("edits", Json::object());
		auto& saved = destination["csxProfiles"][id];
		if (!saved["edits"].is_object())
			saved["edits"] = Json::object();
		if (edits.contains(feature))
			saved["edits"][feature] = edits[feature];
		else
			saved["edits"].erase(feature);
		const auto manual = personal.value("manualEdits", Json::object());
		if (!saved["manualEdits"].is_object())
			saved["manualEdits"] = Json::object();
		if (manual.contains(feature))
			saved["manualEdits"][feature] = manual[feature];
		else
			saved["manualEdits"].erase(feature);
		const auto switches = personal.value("featureSwitches", Json::object());
		if (switches.contains(feature))
			saved["featureSwitches"][feature] = switches.at(feature);
		else if (saved.contains("featureSwitches"))
			saved["featureSwitches"].erase(feature);
		CopyFeatureInteriorEdits(saved["interior"], personal.value("interior", Json::array()), feature);
		CopyFeatureInteriorEdits(destination["csxInteriorEdits"], origin.value("csxInteriorEdits", Json::array()), feature);
	}

	/** Copies appearance metadata owned by a page, including its hosted controls. */
	inline void CopyFeatureProfileState(Json& target, const Json& source, const std::string& feature, const std::string& section = {})
	{
		if (FeatureSettingsScope::IncludesAppearance(feature, feature))
			CopyFeatureProfileStateSection(target, source, feature);
		if (FeatureSettingsScope::IsWaterSurfaceScope(feature, "UnifiedWater"))
			CopyFeatureProfileStateSection(target, source, "UnifiedWater");
		if (FeatureSettingsScope::IsWaterHorizonScope(feature, "WaterHorizon"))
			CopyFeatureProfileStateSection(target, source, "WaterHorizon");
		if (source.contains("Presets") && target.contains("Presets")) {
			const auto id = source["Presets"].value("activePackId", std::string{});
			if (id != target["Presets"].value("activePackId", std::string{}))
				return;
			const auto name = section.empty() ? feature : section;
			const auto edits = source["Presets"].value("csxProfiles", Json::object()).value(id, Json::object()).value("interfaceEdits", Json::object());
			auto& saved = target["Presets"]["csxProfiles"][id];
			auto preferences = saved.value("interfaceEdits", Json::object());
			FeatureSettingsScope::Copy(preferences, edits, name);
			if (preferences.empty())
				saved.erase("interfaceEdits");
			else
				saved["interfaceEdits"] = std::move(preferences);
		}
	}
}
