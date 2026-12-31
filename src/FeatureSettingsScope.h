#pragma once

#include "Features/UnifiedWaterSettingsMigration.h"
#include "Features/Upscaling/Foveation/SettingsKeys.h"
#include "Presets/SettingsDomains.h"
#include "SettingsMigrations.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace FeatureSettingsScope
{
	inline constexpr std::string_view kScreenshot = "Screenshot";
	inline constexpr const char* kScreenshotKey = "ScreenshotKey";
	inline constexpr const char* kVR = "VR";
	inline constexpr const char* kReverseZ = "Reverse Z";
	inline constexpr const char* kUnifiedWater = "Unified Water";
	inline constexpr const char* kWaterHorizon = "Water Horizon";
	inline constexpr const char* kUpscaling = "Upscaling";
	inline constexpr std::array<std::string_view, 3> kVRFoveationSections{ kUpscaling, "Screen Space GI", "Screen Space Shadows" };

	/** VR hosts the shared mask and effect FOV switches, not their quality or appearance controls. */
	inline bool IsVRFoveationScope(std::string_view owner, std::string_view section)
	{
		return owner == kVR && std::ranges::find(kVRFoveationSections, section) != kVRFoveationSections.end();
	}

	/** Visuals owns the surface appearance fields while Unified Water retains mesh settings. */
	inline bool IsWaterSurfaceScope(std::string_view owner, std::string_view section)
	{
		return (owner == SettingsMigrations::kAdaptiveBalanceSettingsName || owner == "AdaptiveBrightness") &&
		       (section == kUnifiedWater || section == "UnifiedWater");
	}

	/** The shared horizon control is saved and restored with Visuals. */
	inline bool IsWaterHorizonScope(std::string_view owner, std::string_view section)
	{
		return (owner == SettingsMigrations::kAdaptiveBalanceSettingsName || owner == "AdaptiveBrightness") &&
		       (section == kWaterHorizon || section == "WaterHorizon");
	}

	/** Unified Water's footer owns only the mesh switch, not Visuals' appearance. */
	inline bool IsWaterMeshScope(std::string_view owner, std::string_view section)
	{
		return (owner == kUnifiedWater || owner == "UnifiedWater") &&
		       (section == kUnifiedWater || section == "UnifiedWater");
	}

	inline bool IsPartialSection(std::string_view owner, std::string_view section)
	{
		return IsWaterSurfaceScope(owner, section) || IsWaterMeshScope(owner, section) || IsVRFoveationScope(owner, section);
	}

	/** Includes settings hosted by a page, retaining their existing serialized sections. */
	inline bool Includes(std::string_view owner, std::string_view section)
	{
		return owner == section || (owner == kVR && section == kReverseZ) || IsWaterSurfaceScope(owner, section) || IsWaterHorizonScope(owner, section) || IsVRFoveationScope(owner, section);
	}

	/** Hosted FOV and mesh actions leave appearance profile ownership unchanged. */
	inline bool IncludesAppearance(std::string_view owner, std::string_view section)
	{
		return Includes(owner, section) && !IsWaterMeshScope(owner, section) && !IsVRFoveationScope(owner, section);
	}

	/** Replaces only a page's hosted fields, retaining the other owners' values. */
	inline nlohmann::json MergeSection(std::string_view owner, std::string_view section,
		const nlohmann::json& current, const nlohmann::json& incoming)
	{
		if (!IsPartialSection(owner, section))
			return incoming;
		auto result = current.is_object() ? current : nlohmann::json::object();
		if (IsVRFoveationScope(owner, section)) {
			const auto copyField = [&](std::string_view key) {
				if (const auto value = incoming.find(key); value != incoming.end())
					result[std::string(key)] = *value;
				else
					result.erase(std::string(key));
			};
			if (section == kUpscaling)
				for (const auto key : UpscalingFoveation::kSettingsKeys)
					copyField(key);
			else {
				copyField("EnableFoveated");
				if (section == "Screen Space GI")
					copyField("ExperimentalOCUEffectFoveation");
			}
			return result;
		}
		if (IsWaterMeshScope(owner, section)) {
			if (const auto value = incoming.find("UseOptimisedMeshes"); value != incoming.end())
				result["UseOptimisedMeshes"] = *value;
			else
				result.erase("UseOptimisedMeshes");
			return result;
		}
		auto migrated = incoming;
		UnifiedWaterSettingsMigration::MigrateShallowSurface(result);
		UnifiedWaterSettingsMigration::MigrateShallowSurface(migrated);
		for (const auto key : Presets::kWaterSurfaceSettings) {
			if (const auto value = migrated.find(key); value != migrated.end())
				result[std::string(key)] = *value;
			else
				result.erase(std::string(key));
		}
		if (const auto version = incoming.find("SurfaceVisibilityModelVersion"); version != incoming.end())
			result["SurfaceVisibilityModelVersion"] = *version;
		else
			result.erase("SurfaceVisibilityModelVersion");
		return result;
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
		if (IsWaterMeshScope(name, name)) {
			const auto merged = MergeSection(name, name, target.value(key, nlohmann::json::object()),
				value != source.end() ? *value : nlohmann::json::object());
			if (!merged.empty())
				target[key] = merged;
			else
				target.erase(key);
		} else if (value != source.end())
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
		if (name == kVR) {
			Copy(target, source, kReverseZ);
			for (const auto section : kVRFoveationSections) {
				const auto hosted = MergeSection(name, section, target.value(std::string(section), nlohmann::json::object()),
					source.value(std::string(section), nlohmann::json::object()));
				if (!hosted.empty())
					target[std::string(section)] = hosted;
				else
					target.erase(std::string(section));
			}
		}
		if (IsWaterHorizonScope(name, kWaterHorizon))
			Copy(target, source, kWaterHorizon);
		if (IsWaterSurfaceScope(name, kUnifiedWater)) {
			const auto current = target.value(kUnifiedWater, nlohmann::json::object());
			const auto incoming = source.value(kUnifiedWater, nlohmann::json::object());
			const auto surface = MergeSection(name, kUnifiedWater, current, incoming);
			if (!surface.empty())
				target[kUnifiedWater] = surface;
			else
				target.erase(kUnifiedWater);
		}
	}

	/** Compare a feature's values stored outside its own root section. */
	inline bool MenuSettingsEqual(const nlohmann::json& left, const nlohmann::json& right, std::string_view name)
	{
		const auto* presetA = PresetSelection(left, name);
		const auto* presetB = PresetSelection(right, name);
		if (presetA && presetB ? *presetA != *presetB : presetA != presetB)
			return false;
		if (name == kVR)
			for (const auto section : kVRFoveationSections)
				if (MergeSection(name, section, nlohmann::json::object(), left.value(std::string(section), nlohmann::json::object())) !=
					MergeSection(name, section, nlohmann::json::object(), right.value(std::string(section), nlohmann::json::object())))
					return false;
		if (IsWaterHorizonScope(name, kWaterHorizon) && left.value(kWaterHorizon, nlohmann::json::object()) != right.value(kWaterHorizon, nlohmann::json::object()))
			return false;
		if (IsWaterSurfaceScope(name, kUnifiedWater))
			return MergeSection(name, kUnifiedWater, nlohmann::json::object(), left.value(kUnifiedWater, nlohmann::json::object())) ==
			       MergeSection(name, kUnifiedWater, nlohmann::json::object(), right.value(kUnifiedWater, nlohmann::json::object()));
		if (name != kScreenshot)
			return true;
		const auto* a = ScreenshotShortcut(left);
		const auto* b = ScreenshotShortcut(right);
		return a && b ? *a == *b : a == b;
	}
}
