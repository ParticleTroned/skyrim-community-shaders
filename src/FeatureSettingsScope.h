#pragma once

#include "SettingsMigrations.h"

#include <string>
#include <string_view>

namespace FeatureSettingsScope
{
	inline constexpr std::string_view kScreenshot = "Screenshot";
	inline constexpr const char* kScreenshotKey = "ScreenshotKey";
	inline constexpr const char* kVR = "VR";
	inline constexpr const char* kReverseZ = "Reverse Z";

	/** The VR page also edits Reverse Z, so its footer owns both persisted sections. */
	inline bool Includes(std::string_view owner, std::string_view section)
	{
		return owner == section || (owner == kVR && section == kReverseZ);
	}

	/** Locate the shortcut owned by Screenshot without moving its saved Menu key. */
	inline const nlohmann::json* ScreenshotShortcut(const nlohmann::json& settings)
	{
		const auto menu = settings.find("Menu");
		if (menu == settings.end() || !menu->is_object())
			return nullptr;
		const auto key = menu->find(kScreenshotKey);
		return key == menu->end() ? nullptr : &*key;
	}

	/** Selection metadata belongs to the feature footer even though it lives outside its settings. */
	inline const nlohmann::json* PresetSelection(const nlohmann::json& settings, std::string_view name)
	{
		const auto selection = settings.find("Performance Selection");
		if (selection == settings.end() || !selection->is_object())
			return nullptr;
		const auto features = selection->find("features");
		if (features == selection->end() || !features->is_object())
			return nullptr;
		const auto value = features->find(name);
		return value == features->end() ? nullptr : &*value;
	}

	inline void CopyPresetSelection(nlohmann::json& target, const nlohmann::json& source, std::string_view name)
	{
		if (const auto* value = PresetSelection(source, name)) {
			auto& selection = target["Performance Selection"];
			if (!selection.is_object())
				selection = nlohmann::json::object();
			auto& features = selection["features"];
			if (!features.is_object())
				features = nlohmann::json::object();
			features[std::string(name)] = *value;
		} else if (auto selection = target.find("Performance Selection"); selection != target.end() && selection->is_object()) {
			if (auto features = selection->find("features"); features != selection->end() && features->is_object())
				features->erase(std::string(name));
		}
	}

	/** Replace one feature page's persisted values, retaining all other owners' settings. */
	inline void Copy(nlohmann::json& target, const nlohmann::json& source, std::string_view name)
	{
		CopyPresetSelection(target, source, name);
		if (name == kReverseZ)
			SettingsMigrations::MigrateReverseZStartup(target);
		const std::string key(name);
		auto value = source.find(key);
		if (value == source.end() && name == SettingsMigrations::kEditorSettingsName)
			value = source.find(SettingsMigrations::kLegacyEditorSettingsName);
		if (value != source.end())
			target[key] = *value;
		else
			target.erase(key);
		if (name == SettingsMigrations::kEditorSettingsName)
			target.erase(std::string(SettingsMigrations::kLegacyEditorSettingsName));
		if (name == SettingsMigrations::kAdaptiveBalanceSettingsName)
			for (const auto alias : SettingsMigrations::kLegacyAppearanceSettingsNames)
				target.erase(std::string(alias));
		if (name == kScreenshot) {
			if (const auto* shortcut = ScreenshotShortcut(source)) {
				target["Menu"][kScreenshotKey] = *shortcut;
			} else if (auto menu = target.find("Menu"); menu != target.end() && menu->is_object()) {
				menu->erase(kScreenshotKey);
				if (menu->empty())
					target.erase(menu);
			}
		}
		if (name == kVR)
			Copy(target, source, kReverseZ);
	}

	/** Compare a feature's values stored outside its own root section. */
	inline bool MenuSettingsEqual(const nlohmann::json& left, const nlohmann::json& right, std::string_view name)
	{
		const auto* presetA = PresetSelection(left, name);
		const auto* presetB = PresetSelection(right, name);
		if (presetA && presetB ? *presetA != *presetB : presetA != presetB)
			return false;
		if (name != kScreenshot)
			return true;
		const auto* a = ScreenshotShortcut(left);
		const auto* b = ScreenshotShortcut(right);
		return a && b ? *a == *b : a == b;
	}
}
