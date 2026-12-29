#pragma once

#include <array>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace Presets
{
	using Json = nlohmann::json;
	inline constexpr std::array<std::string_view, 6> kWaterSurfaceSettings = {
		"WaterTintColor", "WaterTintStrength", "ShallowWaterStrength", "ShoreContactMinFadePixels", "ShoreDepthBlendRangeUnits", "ShallowSurfaceDepthRangeUnits"
	};
	inline constexpr unsigned MaxSettingsDepth = 64;
	enum class SettingsDomain
	{
		Appearance,
		Performance,
		Local
	};
	/** Limits profile snapshots to reviewed feature serializers. */
	bool HasProfileSettings(std::string_view feature);
	/** Normalize profile sources before validating strict scene and personal patches. */
	void MigrateVisualPatch(std::string_view feature, Json& values);
	/** Ignore unsupported backend and retired VR entries before validating scene edits. */
	bool SkipInteriorEdit(const Json& entry);
	/** Supplies native shapes for dynamic settings even when the recipient has no saved entries. */
	Json CompleteSettingsSchema(std::string_view feature, Json captured);
	/** Model identities have a native validator instead of a fixed snapshot key set. */
	bool IsDynamicSettingsMap(std::string_view path);
	/** Map fields whose omitted entries must erase inherited values. */
	bool IsCompleteSettingsMap(std::string_view key);
	/** Features whose runtime master switch represents a visual effect. */
	bool HasVisualFeatureSwitch(std::string_view feature);
	/** Serialized master switches shared by domain selection and visual ownership protection. */
	bool IsFeatureSwitchSetting(std::string_view key);

	/** Classifies a serialized setting path; unreviewed features remain local. */
	SettingsDomain Classify(std::string_view feature, std::string_view path);
	/** Selects one ownership domain without changing the feature's serialization format. */
	Json SelectDomain(std::string_view feature, const Json& settings, SettingsDomain domain);
	/** Replaces appearance, retaining quality/local controls and legacy omitted Visuals flags. */
	Json ReplaceAppearance(std::string_view feature, const Json& current, const Json& appearance);
	/** Inherits omitted Visuals flags from matching profiles without changing explicit patch values or quality. */
	Json InheritLegacyVisualsFlags(std::string_view feature, const Json& current, const Json& patch);
	/** Keeps local/quality settings and appearance edits; mixed arrays remain atomic user values. */
	Json PersonalSettings(std::string_view feature, const Json& current, const Json& baseline);
	/** Recursive object overlay; arrays and complete settings maps replace inherited values. */
	void Overlay(Json& target, const Json& patch);
	/** Returns baseline-relative edits, preserving complete arrays and settings maps. */
	Json Difference(const Json& current, const Json& baseline);
	/** Removes keys supplied by a patch, including overlapping nested objects. */
	void RemoveCovered(Json& edits, const Json& patch);
	enum class ValidationMode
	{
		ClosedPatch,
		SettingsSnapshot
	};
	/** Snapshots also allow new map entries and resized lists; native loaders validate their contents. */
	bool ValidatePatch(const Json& patch, const Json& schema, std::string& error, const std::string& path = "", ValidationMode mode = ValidationMode::ClosedPatch);
}
